// 自动化流程引擎(src/automation/)的单元测试。
// 运行：构建后执行 ctest，或者直接运行 tst_automation 这个程序
#include <QFile>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QTest>
#include <QTcpSocket>
#include <QTcpServer>
#include <QStandardPaths>
#include <QDir>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "scripttimeout.h"
#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "automation/describe.h"
#include "automation/condition.h"
#include "automation/extractor.h"
#include "automation/bytepattern.h"
#include "automation/flow.h"
#include "automation/flowcode.h"
#include "automation/recordfile.h"
#include "automation/flowrunner.h"
#include "automation/flowvalidator.h"
#include "automation/rule.h"
#include "automation/variables.h"
#include "data/commandstore.h"
#include "data/filestore.h"

using namespace Automation;

namespace {

// 用 JSON 写提取规则，跟用户在配置文件里写的一样
// 极简的 JSON Schema 校验：只支持 docs/automation.schema.json 用到的那几样
// ($ref、anyOf、type、enum、const、required、properties、additionalProperties、propertyNames、items、
//  minLength、minimum、exclusiveMinimum)。用来保证文档里的 Schema 跟引擎一致
void checkSchema(const QJsonValue &value, const QJsonObject &schema, const QJsonObject &root, const QString &path,
                 QStringList *errors)
{
    if (schema.contains("$ref")) {
        const QString ref = schema.value("$ref").toString();  // 只有 "#/$defs/名字" 这种
        checkSchema(value, root.value("$defs").toObject().value(ref.section('/', -1)).toObject(), root, path, errors);
        return;
    }
    if (schema.contains("anyOf")) {
        bool any = false;
        QStringList firstErrors;
        for (const QJsonValue &branch : schema.value("anyOf").toArray()) {
            QStringList branchErrors;
            checkSchema(value, branch.toObject(), root, path, &branchErrors);
            if (branchErrors.isEmpty()) {
                any = true;
                break;
            }
            if (firstErrors.isEmpty() || branchErrors.size() < firstErrors.size())
                firstErrors = branchErrors;
        }
        if (!any)
            errors->append(QStringLiteral("%1: no anyOf branch matches (closest: %2)").arg(path, firstErrors.join("; ")));
    }
    if (schema.contains("type")) {
        const QJsonValue type = schema.value("type");
        const QStringList types = type.isArray() ? QVariant(type.toArray().toVariantList()).toStringList()
                                                 : QStringList{type.toString()};
        auto is = [&](const QString &t) {
            if (t == "object") return value.isObject();
            if (t == "array") return value.isArray();
            if (t == "string") return value.isString();
            if (t == "boolean") return value.isBool();
            if (t == "number") return value.isDouble();
            if (t == "integer") return value.isDouble() && value.toDouble() == std::floor(value.toDouble());
            return false;
        };
        if (std::none_of(types.cbegin(), types.cend(), is)) {
            errors->append(QStringLiteral("%1: expected %2").arg(path, types.join('|')));
            return;
        }
    }
    if (schema.contains("const") && value != schema.value("const"))
        errors->append(QStringLiteral("%1: must be %2").arg(path, schema.value("const").toString()));
    if (schema.contains("enum") && !schema.value("enum").toArray().contains(value))
        errors->append(QStringLiteral("%1: %2 not in enum").arg(path, value.toVariant().toString()));
    if (value.isString() && schema.contains("minLength") && value.toString().size() < schema.value("minLength").toInt())
        errors->append(QStringLiteral("%1: too short").arg(path));
    if (value.isDouble()) {
        if (schema.contains("minimum") && value.toDouble() < schema.value("minimum").toDouble())
            errors->append(QStringLiteral("%1: below minimum").arg(path));
        if (schema.contains("exclusiveMinimum") && value.toDouble() <= schema.value("exclusiveMinimum").toDouble())
            errors->append(QStringLiteral("%1: not above exclusiveMinimum").arg(path));
    }
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (const QJsonValue &key : schema.value("required").toArray()) {
            if (!object.contains(key.toString()))
                errors->append(QStringLiteral("%1: missing %2").arg(path, key.toString()));
        }
        const QJsonObject properties = schema.value("properties").toObject();
        const QJsonValue additional = schema.value("additionalProperties");
        const QRegularExpression namePattern(schema.value("propertyNames").toObject().value("pattern").toString());
        for (auto it = object.begin(); it != object.end(); ++it) {
            const QString childPath = path + '.' + it.key();
            if (schema.contains("propertyNames") && !namePattern.match(it.key()).hasMatch())
                errors->append(QStringLiteral("%1: bad property name").arg(childPath));
            if (properties.contains(it.key()))
                checkSchema(it.value(), properties.value(it.key()).toObject(), root, childPath, errors);
            else if (additional.isBool() && !additional.toBool())
                errors->append(QStringLiteral("%1: unknown field").arg(childPath));
            else if (additional.isObject())
                checkSchema(it.value(), additional.toObject(), root, childPath, errors);
        }
    }
    if (value.isArray() && schema.contains("items")) {
        const QJsonArray array = value.toArray();
        for (qsizetype i = 0; i < array.size(); ++i)
            checkSchema(array.at(i), schema.value("items").toObject(), root, QStringLiteral("%1[%2]").arg(path).arg(i), errors);
    }
}

QJsonObject loadSchema()
{
    QFile file(QStringLiteral(VELIX_DOCS_DIR "/automation.schema.json"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QStringList schemaErrors(const QJsonObject &config)
{
    const QJsonObject schema = loadSchema();
    QStringList errors;
    checkSchema(config, schema, schema, QStringLiteral("$"), &errors);
    return errors;
}

// 文档里标了 velix 的完整例子
QList<QJsonObject> docExamples(const QString &name)
{
    QFile file(QStringLiteral(VELIX_DOCS_DIR "/") + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QString text = QString::fromUtf8(file.readAll());
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QList<QJsonObject> examples;
    qsizetype at = 0;
    const QString open = QStringLiteral("```json velix\n");
    while ((at = text.indexOf(open, at)) >= 0) {
        const qsizetype start = at + open.size();
        const qsizetype end = text.indexOf(QStringLiteral("\n```"), start);
        examples.append(QJsonDocument::fromJson(text.mid(start, end - start).toUtf8()).object());
        at = end;
    }
    return examples;
}

Extract makeExtract(const char *json)
{
    Extract rule;
    QString error;
    if (!Extract::fromJson(QJsonDocument::fromJson(json).object(), rule, &error))
        qFatal("测试里的提取规则写错了：%s", qPrintable(error));
    return rule;
}

Rule makeRule(const char *json)
{
    Rule rule;
    QString error;
    if (!Rule::fromJson(QJsonDocument::fromJson(json).object(), rule, &error))
        qFatal("测试里的规则写错了：%s", qPrintable(error));
    return rule;
}

// 给规则引擎喂几行，返回每一行之后累计触发了几次
QList<int> feed(RuleEngine &engine, const QStringList &lines)
{
    QSignalSpy spy(&engine, &RuleEngine::triggered);
    QList<int> counts;
    for (const QString &line : lines) {
        engine.feedLine(line);
        counts.append(int(spy.size()));
    }
    return counts;
}

// 一组流程，用 JSON 数组写
QList<Flow> makeFlows(const char *json)
{
    QList<Flow> flows;
    const QJsonArray array = QJsonDocument::fromJson(json).array();
    for (const QJsonValue &value : array) {
        Flow flow;
        QString error;
        if (!Flow::fromJson(value.toObject(), flow, &error))
            qFatal("测试里的流程写错了：%s", qPrintable(error));
        flows.append(flow);
    }
    return flows;
}

// 假设备：收到某条命令，过几毫秒回几行(跟真设备一样是"之后"才回)。
// ignoreFirst：前几次收到命令装作没听见，用来测超时重试
struct FakeDevice
{
    explicit FakeDevice(FlowRunner &runner)
    {
        QObject::connect(&runner, &FlowRunner::sendRequested, &context, [this, &runner](const QByteArray &data) {
            received.append(data);
            if (ignoreFirst > 0) {
                --ignoreFirst;
                return;
            }
            const QStringList lines = replies.value(data);
            if (immediate) {  // 在发送的信号里就直接回：测"回复快到还没开始等"
                for (const QString &line : lines)
                    runner.feedLine(line);
                return;
            }
            QTimer::singleShot(5, &context, [&runner, lines] {
                for (const QString &line : lines)
                    runner.feedLine(line);
            });
        });
    }

    QObject context;  // 信号连接和定时器挂在它上面，FakeDevice 没了连接就自动断开
    QHash<QByteArray, QStringList> replies;
    QList<QByteArray> received;
    int ignoreFirst = 0;
    bool immediate = false;
};

// 运行一个流程直到结束，返回结果；日志放进 log
FlowRunner::Result runFlow(FlowRunner &runner, const QString &flowId, QStringList *log = nullptr)
{
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QSignalSpy logs(&runner, &FlowRunner::logMessage);
    if (!runner.start(flowId))
        qFatal("流程 %s 启动不了", qPrintable(flowId));
    if (finished.isEmpty() && !finished.wait(3000))
        qFatal("流程 %s 3 秒内没结束", qPrintable(flowId));
    if (log) {
        for (const QList<QVariant> &args : logs)
            log->append(args.at(0).toString());
    }
    return finished.at(0).at(0).value<FlowRunner::Result>();
}

Condition makeCondition(const char *json)
{
    Condition condition;
    QString error;
    if (!Condition::fromJson(QJsonDocument::fromJson(json).object(), condition, &error))
        qFatal("测试里的条件写错了：%s", qPrintable(error));
    return condition;
}

} // namespace

class TestAutomation : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void extractAfterKeyword();
    void extractSplitFixedRegex();
    void extractJsonPath();
    void extractConfigErrors();
    void parseNumbers();
    void conditionTextVersusNumber();
    void conditionOtherOperators();
    void conditionConfigErrors();
    void requirementExample();

    void ruleTriggerModes();
    void ruleIgnoresUnrelatedLines();
    void ruleOnceAndBusy();
    void ruleConfigErrors();
    void ruleReportsUnevaluableValue();
    void channelExtractConfig();
    void ruleOnChannelValues();
    void ruleConditionGroups();
    void ruleRisingEdge();
    void triggerValuesReachFlow();
    void onConnectConfig();
    void setStepCalculates();
    void keptVariablesSurviveRuns();
    void sharedValueUpdatesRunner();

    void flowSendAndWait();
    void flowControlsChannelSend();
    void flowWaitsForChannelValue();
    void flowConditionGroups();
    void flowSoundStep();
    void flowRetryAndResend();
    void flowMonitorAndResume();
    void flowIfBranch();
    void flowSubflowResults();
    void flowRequirementExample();
    void flowIgnoresStaleLines();
    void flowFastReplyNotMissed();
    void flowStop();
    void startWithDelay();
    void flowCommandReference();
    void flowParseErrors();
    void flowValidation();

    void storeLoadAndSave();
    void storeKeepsUnreadableConfig();
    void storeExampleRunsWithTestData();
    void profilesSwitchAndSave();
    void profilesImportExport();
    void profilesMigrateWaitTimeout();
    void profilesMigrateAirchicoTargets();
    void referenceExamplesLoad();
    void describeSteps();
    void logLevelColors();
    void currentFlowIdIsOuterFlow();
    void describeCheckPlainReadable();
    void transferStep();
    void transferStepFailsOrStops();
    void variablesExpand();
    void hexVariables();
    void bytePattern();
    void waitForBytes();
    void storeVariables();
    void fileTags();
    void variableFileBy();
    void variableCaseSensitivity();
    void defaultFirmwareTargets();
    void fileFoldersAndSearch();
    void nestedFolders();
    void schemaMatchesEngine();
    void flowRepeatTimes();
    void flowRepeatUntil();
    void flowGotoOnTimeout();
    void flowGotoOutOfRepeat();
    void flowSetAndSaveAs();
    void storeRuntimeVariables();
    void askedVariables();
    void ruleSources();
    void recordStep();
    void runProgramStep();
    void httpStep();
    void scriptStep();
    void transferProblemsBeforeRun();
    void flowNotify();
    void flowEndlessLoopStops();
    void flowCleanupRunsOnFailureAndStop();
    void flowCleanupCodeAndValidation();
    void flowNewStepErrors();
    void stopAndSetFlowsDoNotDangleCurrentStep();
    void calculateDoesNotPolluteGlobalEngine();
    void ruleCountAndConsecutiveWhileBusy();
    void scriptIncrementAndNaNNumberParsing();
    void byteWaitManyBackToBackMatchesWithoutRecursion();
    void flowParamsLocalsAndCallArgs();
    void flowCodeRoundTripAllSteps();
    void exprConditionsWhileBreakContinueAndReturnValue();
    void localsKeepDeclarationOrder();
    void callSaveAsTakesOnlyReturnValue();
    void exprRejectsChannelExtract();
    void sharedValueWhileShadowedByLocal();
    void extensionStep();
    void checksumStep();
    void forEachFolder();
    void fileScopeAndSort();
    void fileTagStep();
    void fileOperationSteps();
    void modbusStep();
    void varDeclarations();
    void scriptChoicesResolveAndRoundTrip();
    void runInputsBelongToEachFlow();
    void flowNeedsDeviceCheck();
};

void TestAutomation::flowControlsChannelSend()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id":"Channel","steps":[
        {"type":"channelSend","action":"start"},
        {"type":"channelSend","action":"once"},
        {"type":"channelSend","action":"stop"}
    ]}])json"));
    QStringList actions;
    connect(&runner, &FlowRunner::channelSendRequested, &runner,
            [&actions](const QString &action, const QString &, bool *ok, QString *) {
        actions.append(action);
        *ok = true;
    });
    QCOMPARE(runFlow(runner, "Channel"), FlowRunner::Result::Success);
    QCOMPARE(actions, (QStringList{"start", "once", "stop"}));

    QString error;
    Step step;
    QVERIFY(!Step::fromJson({{"type", "channelSend"}, {"action", "invalid"}}, step, "step", &error));
    QVERIFY(error.contains("action"));
    QVERIFY(!Step::fromJson({{"type", "channelSend"}}, step, "step", &error));

    FlowRunner failing;
    failing.setFlows(makeFlows(R"json([{"id":"Channel","steps":[{"type":"channelSend","action":"start"}]}])json"));
    QCOMPARE(runFlow(failing, "Channel"), FlowRunner::Result::Failed);
    Step named;
    QVERIFY(Step::fromJson({{"type", "channelSend"}, {"action", "start"}, {"profile", "speed"}}, named,
                           "step", &error));
    QCOMPARE(named.channelProfile, QStringLiteral("speed"));
    QCOMPARE(named.toJson().value("profile").toString(), QStringLiteral("speed"));
}

void TestAutomation::sharedValueUpdatesRunner()
{
    AutomationStore store;
    QStringList errors;
    const QJsonObject config{{"variables", QJsonObject{{"SPEED", QJsonObject{{"value", "100"}, {"static", true}}}}},
        {"flows", QJsonArray{QJsonObject{{"id", "Send"}, {"steps", QJsonArray{QJsonObject{
            {"type", "send"}, {"data", "SPEED ${SPEED}"}}}}}}},
        {"rules", QJsonArray{QJsonObject{{"id", "High"}, {"name", "High"},
            {"extract", QJsonObject{{"mode", "whole_line"}}},
            {"condition", QJsonObject{{"op", ">"}, {"expected", "${SPEED}"}}},
            {"trigger", QJsonObject{{"mode", "once"}}},
            {"startFlow", "Send"}}}}};
    QVERIFY(store.load(config, nullptr, &errors));
    FlowRunner runner;
    runner.setVariables(store.variables());
    runner.setKeptVariables(store.keptVariables());
    RuleEngine rules;
    rules.setRules(store.runtimeRules());
    QSignalSpy triggered(&rules, &RuleEngine::triggered);
    rules.feedLine(QStringLiteral("200"));
    QCOMPARE(triggered.size(), 1);
    QObject::connect(&store, &AutomationStore::keptValueChanged, &runner, &FlowRunner::setSharedValue);
    QVERIFY(store.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("150")));
    QCOMPARE(store.variables().value(QStringLiteral("SPEED")), QStringLiteral("150"));
    QCOMPARE(store.runtimeRules().first().condition.expected, QStringLiteral("150"));
    rules.updateRules(store.runtimeRules());
    rules.feedLine(QStringLiteral("200"));
    QCOMPARE(triggered.size(), 1); // 变量更新不能让 once 规则重新触发
    QCOMPARE(store.runtimeFlows().first().steps.front().inlineCommand.content, QStringLiteral("SPEED ${SPEED}"));
    runner.setFlows(store.runtimeFlows());
    QStringList sent;
    QObject::connect(&runner, &FlowRunner::sendRequested, &runner,
                     [&sent](const QByteArray &data, const QString &) { sent.append(QString::fromUtf8(data).trimmed()); });
    QVERIFY(runner.start(QStringLiteral("Send")));
    QCOMPARE(sent, QStringList{QStringLiteral("SPEED 150")});
    QVERIFY(store.toJson().value("variables").toObject().value("SPEED").toObject().value("value").toString()
            == QStringLiteral("150"));
    QVERIFY(!store.setSharedValue(QStringLiteral("UNKNOWN"), QStringLiteral("1")));

    // 共享变量在运行中途被滑条/控件修改时，正在跑的流程后续步骤立刻用到新值
    AutomationStore live;
    const QJsonObject liveConfig{
        {"variables", QJsonObject{{"SPEED", QJsonObject{{"value", "150"}, {"static", true}}}}},
        {"flows", QJsonArray{QJsonObject{{"id", "Live"}, {"steps", QJsonArray{
            QJsonObject{{"type", "wait"}, {"match", "OK"}, {"timeoutMs", 1000}},
            QJsonObject{{"type", "send"}, {"data", "SPEED ${SPEED}"}}}}}}}};
    QVERIFY2(live.load(liveConfig, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowRunner liveRunner;
    liveRunner.setFlows(live.runtimeFlows());
    liveRunner.setVariables(live.variables());
    liveRunner.setKeptVariables(live.keptVariables());
    QObject::connect(&live, &AutomationStore::keptValueChanged, &liveRunner, &FlowRunner::setSharedValue);
    QStringList liveSent;
    QObject::connect(&liveRunner, &FlowRunner::sendRequested, &liveRunner,
                     [&liveSent](const QByteArray &data, const QString &) { liveSent.append(QString::fromUtf8(data).trimmed()); });
    QVERIFY(liveRunner.start(QStringLiteral("Live")));
    QVERIFY(live.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("180")));
    liveRunner.feedLine(QStringLiteral("OK"));
    QVERIFY(!liveRunner.isRunning());
    QCOMPARE(liveSent, QStringList{QStringLiteral("SPEED 180")});

    // 非结构性共享变量只更新运行时变量表，不需要重建规则/流程；结构性位置(如正则/规则阈值)才需刷新
    AutomationStore plain;
    const QJsonObject plainConfig{{"variables", QJsonObject{
        {"SPEED", QJsonObject{{"value", "100"}, {"static", true}}},
        {"LIMIT", QJsonObject{{"value", "10"}, {"static", true}}},
        {"COUNT", QJsonObject{{"value", "0"}, {"static", true}}}}},
        {"flows", QJsonArray{QJsonObject{{"id", "Send"}, {"steps", QJsonArray{
            QJsonObject{{"type", "send"}, {"data", "SPEED ${SPEED}"}},
            QJsonObject{{"type", "set"}, {"name", "COUNT"}, {"value", "${COUNT} + 1"}}}}}}},
        {"rules", QJsonArray{QJsonObject{{"id", "High"}, {"name", "High"},
            {"extract", QJsonObject{{"mode", "whole_line"}}},
            {"condition", QJsonObject{{"op", ">"}, {"expected", "${LIMIT}"}}},
            {"startFlow", "Send"}}}}};
    QVERIFY2(plain.load(plainConfig, nullptr, &errors), qPrintable(errors.join('\n')));
    QSignalSpy refreshed(&plain, &AutomationStore::runtimeValuesChanged);
    QVERIFY(plain.setSharedValue(QStringLiteral("COUNT"), QStringLiteral("5")));
    QCOMPARE(refreshed.size(), 0);
    QVERIFY(plain.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("120")));
    QCOMPARE(refreshed.size(), 0);
    QVERIFY(plain.setSharedValue(QStringLiteral("LIMIT"), QStringLiteral("20")));
    QCOMPARE(refreshed.size(), 1);
    QCOMPARE(plain.runtimeRules().first().condition.expected, QStringLiteral("20"));
}

void TestAutomation::extractAfterKeyword()
{
    const Extract crc = makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC"})");
    QCOMPARE(extract(crc, "INV Flash CRC :0xb76a"), QString("0xb76a"));  // 跳过空格和冒号
    QCOMPARE(extract(crc, "  INV Flash CRC=0xb76a  "), QString("0xb76a"));
    QCOMPARE(extract(crc, "INV EEPROM CRC :0x1234"), std::nullopt);   // 关键字不在这一行
    QCOMPARE(extract(crc, "inv flash crc :0xb76a"), std::nullopt);    // 默认分大小写

    const Extract anyCase = makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC", "caseSensitive": false})");
    QCOMPARE(extract(anyCase, "inv flash crc :0xb76a"), QString("0xb76a"));

    const Extract temp = makeExtract(R"({"mode": "after_keyword", "keyword": "温度"})");
    QCOMPARE(extract(temp, "温度：25.5"), QString("25.5"));  // 中文冒号也跳过

    const Extract arrow = makeExtract(R"({"mode": "after_keyword", "keyword": "mode", "delimiter": "->"})");
    QCOMPARE(extract(arrow, "mode -> RUN"), QString("RUN"));

    // 关键字后面什么都没有：取到了，只是空的("字段存在")
    QCOMPARE(extract(crc, "INV Flash CRC :"), QString(""));

    // 按位置取：关键字后面原样数，空格、冒号都算一位(用户板子的输出，CRC 后面 4 个空格)
    const QString board = "INV Flash CRC    :0xb76a";
    const Extract byPosition = makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 6, "length": 6})");
    QCOMPARE(extract(byPosition, board), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 1, "length": 5})"), board),
             QString("    :"));  // 不跳过
    QCOMPARE(extract(makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 8})"), board),
             QString("b76a"));  // 不写 length：取到行尾
    QCOMPARE(extract(makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 20, "length": 2})"), board),
             std::nullopt);  // 后面没这么多字符
    QCOMPARE(extract(crc, board), QString("0xb76a"));  // 老配置没写 position：照旧跳过空格和冒号

    // 存出来再读回去，位置还在；老配置存回去还是老写法
    Extract copy;
    QVERIFY(Extract::fromJson(byPosition.toJson(), copy, nullptr));
    QCOMPARE(copy.position, 6);
    QCOMPARE(copy.length, 6);
    QVERIFY(Extract::fromJson(crc.toJson(), copy, nullptr));
    QCOMPARE(copy.position, 0);
    QCOMPARE(describeExtract(byPosition), QString("INV Flash CRC 后第 6 位起 6 位"));

    QString error;
    QVERIFY(!Extract::fromJson(QJsonDocument::fromJson(
        R"({"mode": "after_keyword", "keyword": "A", "position": 2, "length": 0})").object(), copy, &error));
    QVERIFY(error.contains("取几位"));
}

void TestAutomation::extractSplitFixedRegex()
{
    const QString line = "OK,12,0x1F";
    QCOMPARE(extract(makeExtract(R"({"mode": "split", "delimiter": ",", "index": 2})"), line), QString("0x1F"));
    QCOMPARE(extract(makeExtract(R"({"mode": "split", "delimiter": ",", "index": -1})"), line), QString("0x1F"));
    QCOMPARE(extract(makeExtract(R"({"mode": "split", "delimiter": ",", "index": 5})"), line), std::nullopt);

    const QString crcLine = "INV Flash CRC :0xb76a";
    QCOMPARE(extract(makeExtract(R"({"mode": "fixed", "offset": 15, "length": 6})"), crcLine), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "fixed", "offset": 15})"), crcLine), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "fixed", "offset": 40})"), crcLine), std::nullopt);

    // 正则里有 )" 会提前结束 R"(...)"，所以换成 R"re(...)re" 这种自定义结尾
    QCOMPARE(extract(makeExtract(R"re({"mode": "regex", "pattern": "CRC\\s*:\\s*(0x[0-9a-f]+)"})re"), crcLine), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "regex", "pattern": "0x[0-9a-f]+"})"), crcLine), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "regex", "pattern": "EEPROM"})"), crcLine), std::nullopt);

    QCOMPARE(extract(makeExtract(R"({"mode": "whole_line"})"), crcLine), crcLine);
    QCOMPARE(extract(makeExtract("{}"), crcLine), crcLine);  // 不写模式就是整行
}

void TestAutomation::extractJsonPath()
{
    const QString line = R"({"inv": {"crc": "0xb76a", "temp": 25.5, "ok": true}, "list": [1, 2]})";
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "inv.crc"})"), line), QString("0xb76a"));
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "inv.temp"})"), line), QString("25.5"));
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "inv.ok"})"), line), QString("true"));
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "list.1"})"), line), QString("2"));
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "inv.missing"})"), line), std::nullopt);
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "list.9"})"), line), std::nullopt);
    QCOMPARE(extract(makeExtract(R"({"mode": "json", "path": "inv.crc"})"), "不是 JSON"), std::nullopt);
}

void TestAutomation::extractConfigErrors()
{
    auto error = [](const char *json) {
        Extract rule;
        QString message;
        const bool ok = Extract::fromJson(QJsonDocument::fromJson(json).object(), rule, &message);
        return ok ? QString() : message;
    };
    QVERIFY(error(R"({"mode": "after_keyword"})").contains("keyword"));
    QVERIFY(error(R"({"mode": "split"})").contains("delimiter"));
    QVERIFY(error(R"({"mode": "fixed", "offset": -1})").contains("offset"));
    // 下面两处用普通字符串：Qt 的 moc 看不懂原始字符串里不成对的括号
    QVERIFY(error("{\"mode\": \"regex\", \"pattern\": \"(abc\"}").contains("正则"));
    QVERIFY(error(R"({"mode": "after_keywords", "keyword": "x"})").contains("不认识"));

    // 存出来再读回去，规则不变
    const Extract original = makeExtract(R"({"mode": "after_keyword", "keyword": "CRC", "delimiter": "->", "caseSensitive": false})");
    Extract copy;
    QVERIFY(Extract::fromJson(original.toJson(), copy, nullptr));
    QCOMPARE(copy.keyword, QString("CRC"));
    QCOMPARE(copy.delimiter, QString("->"));
    QCOMPARE(copy.caseSensitive, false);
}

void TestAutomation::parseNumbers()
{
    QCOMPARE(parseNumber("0x1F"), 31.0);
    QCOMPARE(parseNumber("0XB76A"), 46954.0);
    QCOMPARE(parseNumber("0b101"), 5.0);
    QCOMPARE(parseNumber(" 42 "), 42.0);
    QCOMPARE(parseNumber("-3.5"), -3.5);
    QCOMPARE(parseNumber("1e3"), 1000.0);
    QCOMPARE(parseNumber("abc"), std::nullopt);
    QCOMPARE(parseNumber("0xZZ"), std::nullopt);
    QCOMPARE(parseNumber(""), std::nullopt);
}

// 需求文档 4.2："明确文本比较和数值比较的区别"
void TestAutomation::conditionTextVersusNumber()
{
    const QString value = "0xB76A";
    QVERIFY(!evaluate(makeCondition(R"({"op": "==", "expected": "0xb76a"})"), value).matched);  // == 默认按文本
    QVERIFY(evaluate(makeCondition(R"({"op": "==", "expected": "0xb76a", "caseSensitive": false})"), value).matched);
    QVERIFY(evaluate(makeCondition(R"({"op": "==", "expected": "0xb76a", "compare": "number"})"), value).matched);
    QVERIFY(evaluate(makeCondition(R"({"op": "==", "expected": 46954, "compare": "number"})"), value).matched);

    // > < 默认按数值："10" > "9" 按文本是错的("1" 比 "9" 小)，按数值才对
    QVERIFY(evaluate(makeCondition(R"({"op": ">", "expected": "9"})"), QString("10")).matched);
    QVERIFY(!evaluate(makeCondition(R"({"op": ">", "expected": "9", "compare": "text"})"), QString("10")).matched);
    QVERIFY(evaluate(makeCondition(R"({"op": "<=", "expected": "0x20"})"), QString("32")).matched);

    // 提取到的不是数：不满足，原因写清楚
    const Evaluation notNumber = evaluate(makeCondition(R"({"op": ">", "expected": "9"})"), QString("abc"));
    QVERIFY(!notNumber.matched);
    QVERIFY(notNumber.reason.contains("不是数字"));
}

void TestAutomation::conditionOtherOperators()
{
    QVERIFY(evaluate(makeCondition(R"({"op": "exists"})"), QString("")).matched);
    QVERIFY(!evaluate(makeCondition(R"({"op": "exists"})"), std::nullopt).matched);
    QVERIFY(evaluate(makeCondition(R"({"op": "not_exists"})"), std::nullopt).matched);
    QVERIFY(!evaluate(makeCondition(R"({"op": "==", "expected": "x"})"), std::nullopt).matched);

    QVERIFY(evaluate(makeCondition(R"({"op": "contains", "expected": "READY"})"), QString("BOOT READY v1.2")).matched);
    QVERIFY(!evaluate(makeCondition(R"({"op": "contains", "expected": "ready"})"), QString("BOOT READY")).matched);
    QVERIFY(evaluate(makeCondition(R"({"op": "not_contains", "expected": "ERR"})"), QString("OK")).matched);

    QVERIFY(evaluate(makeCondition(R"({"op": "regex", "expected": "^v\\d+\\.\\d+$"})"), QString("v1.2")).matched);
    QVERIFY(!evaluate(makeCondition(R"({"op": "regex", "expected": "^v\\d+\\.\\d+$"})"), QString("v1.2b")).matched);
}

void TestAutomation::conditionConfigErrors()
{
    auto error = [](const char *json) {
        Condition condition;
        QString message;
        const bool ok = Condition::fromJson(QJsonDocument::fromJson(json).object(), condition, &message);
        return ok ? QString() : message;
    };
    QVERIFY(error(R"({"op": "=", "expected": "1"})").contains("不认识"));
    QVERIFY(error(R"({"op": ">", "expected": "abc"})").contains("不是数字"));  // 大于默认按数值
    QVERIFY(error(R"({"op": "contains"})").contains("expected"));
    QVERIFY(error("{\"op\": \"regex\", \"expected\": \"(abc\"}").contains("正则"));
    QVERIFY(error(R"({"op": "==", "expected": "1", "compare": "num"})").contains("比较方式"));
    QVERIFY(error(R"({"op": "!=", "expected": "0x1234", "compare": "number"})").isEmpty());

    // 存出来再读回去不变
    const Condition original = makeCondition(R"({"op": "!=", "expected": "0x1234", "compare": "number"})");
    Condition copy;
    QVERIFY(Condition::fromJson(original.toJson(), copy, nullptr));
    QCOMPARE(copy.op, Condition::Op::NotEqual);
    QCOMPARE(copy.expected, QString("0x1234"));
    QCOMPARE(copy.compare, Condition::Compare::Number);
}

// 需求文档第三、四节的例子：设备回 "INV Flash CRC :0xb76a"，判断它是不是不等于 0x1234
void TestAutomation::requirementExample()
{
    const Extract rule = makeExtract(R"({"mode": "after_keyword", "keyword": "INV Flash CRC"})");
    const Condition needsUpgrade = makeCondition(R"({"op": "!=", "expected": "0x1234", "compare": "number"})");

    QVERIFY(evaluate(needsUpgrade, extract(rule, "INV Flash CRC :0xb76a")).matched);   // 不一样：要升级
    QVERIFY(!evaluate(needsUpgrade, extract(rule, "INV Flash CRC :0x1234")).matched);  // 一样：跳过
    QVERIFY(!evaluate(needsUpgrade, extract(rule, "INV EEPROM CRC :0xb76a")).matched); // 不是这一行
}

// 温度超过 80 的规则，三种触发方式
// 通道数值：{"mode": "channel", "channel": "温度"}，存进去读回来一样；没填通道名报错；文字行里取不到
void TestAutomation::channelExtractConfig()
{
    Extract e;
    QString error;
    QVERIFY(Extract::fromJson(QJsonObject{{"mode", "channel"}, {"channel", " 温度 "}}, e, &error));
    QVERIFY(e.isChannel());
    QCOMPARE(e.channel, QString("温度"));
    QCOMPARE(e.toJson(), (QJsonObject{{"mode", "channel"}, {"channel", "温度"}}));
    QVERIFY(!extract(e, "温度: 85"));
    QVERIFY(!Extract::fromJson(QJsonObject{{"mode", "channel"}}, e, &error));
    QVERIFY(error.contains("channel"));
    QVERIFY(Extract::fromJson(QJsonObject{{"mode", "channel"}, {"channel", "温度"}}, e, &error));
    QCOMPARE(describeExtract(e), QString("通道「温度」"));
}

namespace {
// 假的通道数据：frame → 温度。没有的帧就是"这一帧没有有效值"；frame 负数取最后一帧
ChannelReader fakeChannel(const QString &name, const QMap<qint64, double> &values)
{
    return [name, values](const QString &channel, qint64 frame) -> std::optional<double> {
        if (channel != name || values.isEmpty())
            return std::nullopt;
        if (frame < 0)
            return values.last();
        return values.contains(frame) ? std::optional<double>(values.value(frame)) : std::nullopt;
    };
}
} // namespace

// 规则按帧判断通道值：文字行不管；没有值的帧不打断「连续」；触发时带上「温度 = 95」
void TestAutomation::ruleOnChannelValues()
{
    //                         0    1    2   (3 没有值)  4    5
    const QMap<qint64, double> temps{{0, 70}, {1, 85}, {2, 90}, {4, 95}, {5, 60}};
    RuleEngine engine;
    engine.setChannelReader(fakeChannel("温度", temps));
    engine.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "consecutive", "n": 3},
        "extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">", "expected": 80}})")});
    QVERIFY(engine.hasChannelRules());
    QSignalSpy spy(&engine, &RuleEngine::triggered);
    engine.feedLine("温度 = 99");  // 文字行不看
    QCOMPARE(spy.size(), 0);
    engine.feedFrames(0, 6);
    QCOMPARE(spy.size(), 1);  // 85、90、(3 跳过)、95 连续三帧
    QCOMPARE(spy.at(0).at(2).toString(), QString("温度 = 95"));

    // 每次满足都触发：85、90、95 三帧
    RuleEngine every;
    every.setChannelReader(fakeChannel("温度", temps));
    every.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool",
        "extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">=", "expected": 85}})")});
    QSignalSpy everySpy(&every, &RuleEngine::triggered);
    every.feedFrames(0, 6);
    QCOMPARE(everySpy.size(), 3);

    // 没有接通道(读不到)、普通规则：都不受 feedFrames 影响
    RuleEngine plain;
    plain.setRules({makeRule(R"({"id": "line", "startFlow": "Cool", "condition": {"op": "contains", "expected": "OK"}})")});
    QVERIFY(!plain.hasChannelRules());
    QSignalSpy plainSpy(&plain, &RuleEngine::triggered);
    plain.feedFrames(0, 6);
    QCOMPARE(plainSpy.size(), 0);
}

// 规则的组合条件：文字行按行判断(一个条件都没取到值的行不打断「连续」)，通道按帧判断；两种不能混用
void TestAutomation::ruleConditionGroups()
{
    RuleEngine engine;
    engine.setRules({makeRule(R"json({"id": "both", "startFlow": "F", "trigger": {"mode": "consecutive", "n": 2},
        "extract": {"mode": "regex", "pattern": "T=(\\d+)"}, "condition": {"op": ">", "expected": 80},
        "and": [{"extract": {"mode": "regex", "pattern": "H=(\\d+)"}, "condition": {"op": "<", "expected": 50}}]})json"),
                     makeRule(R"json({"id": "any", "startFlow": "G", "condition": {"op": "contains", "expected": "ERR"},
        "or": [{"condition": {"op": "contains", "expected": "FAULT"}}]})json")});
    QSignalSpy spy(&engine, &RuleEngine::triggered);
    engine.feedLine("T=85 H=60");  // 湿度不满足：断开
    engine.feedLine("T=85 H=10");
    engine.feedLine("boot");       // 两个条件都没取到：无关，不打断
    engine.feedLine("T=90 H=20");
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("both"));
    QCOMPARE(spy.at(0).at(3).toString(), QString("90"));  // ${TRIGGER_VALUE}：第一个满足的条件取到的值
    engine.feedLine("HardFAULT at 0x0800");
    QCOMPARE(spy.size(), 2);
    QCOMPARE(spy.at(1).at(0).toString(), QString("any"));

    // 通道：温度 > 80 并且 湿度 < 50，每帧判断
    const QMap<qint64, double> temps{{0, 85}, {1, 90}};
    const QMap<qint64, double> hums{{0, 60}, {1, 40}};
    RuleEngine channels;
    channels.setChannelReader([&](const QString &channel, qint64 frame) -> std::optional<double> {
        const QMap<qint64, double> &values = channel == QStringLiteral("温度") ? temps : hums;
        if (channel != QStringLiteral("温度") && channel != QStringLiteral("湿度"))
            return std::nullopt;
        return values.contains(frame) ? std::optional<double>(values.value(frame)) : std::nullopt;
    });
    channels.setRules({makeRule(R"json({"id": "c", "startFlow": "F",
        "extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">", "expected": 80},
        "and": [{"extract": {"mode": "channel", "channel": "湿度"}, "condition": {"op": "<", "expected": 50}}]})json")});
    QSignalSpy channelSpy(&channels, &RuleEngine::triggered);
    channels.feedFrames(0, 2);
    QCOMPARE(channelSpy.size(), 1);
    QCOMPARE(channelSpy.at(0).at(2).toString(), QString("温度 = 90"));

    // 往返；文字行和通道混用、and 和 or 同时写：读不进来
    const Rule rule = makeRule(R"json({"id": "r", "startFlow": "F", "condition": {"op": "contains", "expected": "A"},
        "or": [{"condition": {"op": "contains", "expected": "B"}}]})json");
    Rule again;
    QString error;
    QVERIFY(Rule::fromJson(rule.toJson(), again, &error));
    QCOMPARE(again.toJson(), rule.toJson());
    QVERIFY(again.anyCheck && again.moreChecks.size() == 1);
    QVERIFY(!Rule::fromJson(QJsonDocument::fromJson(R"json({"id": "m", "startFlow": "F", "condition": {"op": "exists"},
        "and": [{"extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": "exists"}}]})json").object(), again, &error));
    QVERIFY2(error.contains(QStringLiteral("通道")), qPrintable(error));
    QVERIFY(!Rule::fromJson(QJsonDocument::fromJson(R"json({"id": "m", "startFlow": "F", "condition": {"op": "exists"},
        "and": [{"condition": {"op": "exists"}}], "or": [{"condition": {"op": "exists"}}]})json").object(), again, &error));
}

// 变成满足时触发：刚满足触发一次，一直满足不再触发，不满足以后再满足又触发；n 防毛刺；忙时不丢
void TestAutomation::ruleRisingEdge()
{
    const QStringList lines = {"T=70", "T=85", "T=90", "hello", "T=95", "T=60", "T=82", "T=83"};
    //                          不满足  满足(触发) 满足     无关      满足      不满足   满足(再触发) 满足
    RuleEngine engine;
    engine.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "rising"},
        "extract": {"mode": "after_keyword", "keyword": "T="}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(engine, lines), (QList<int>{0, 1, 1, 1, 1, 1, 2, 2}));

    // n = 2：连续两次满足才算满足，单独一次毛刺不触发
    RuleEngine debounced;
    debounced.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "rising", "n": 2},
        "extract": {"mode": "after_keyword", "keyword": "T="}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(debounced, {"T=85", "T=60", "T=85", "T=86", "T=90"}), (QList<int>{0, 0, 0, 1, 1}));

    // 有流程在跑时满足了：先不算，流程结束后下一次还满足就触发(这次超限不丢)
    RuleEngine busy;
    busy.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "rising"},
        "extract": {"mode": "after_keyword", "keyword": "T="}, "condition": {"op": ">", "expected": 80}})")});
    QSignalSpy suppressed(&busy, &RuleEngine::suppressed);
    busy.setBusy(true);
    QCOMPARE(feed(busy, {"T=85"}), (QList<int>{0}));
    QCOMPARE(suppressed.size(), 1);
    busy.setBusy(false);
    QCOMPARE(feed(busy, {"T=86", "T=87"}), (QList<int>{1, 1}));

    // 读写 JSON
    Rule copy;
    const Rule rising = makeRule(R"({"id": "r", "startFlow": "F", "trigger": {"mode": "rising", "n": 3},
        "extract": {"mode": "whole_line"}, "condition": {"op": "contains", "expected": "x"}})");
    QVERIFY(Rule::fromJson(rising.toJson(), copy, nullptr));
    QVERIFY(copy.trigger == Rule::Trigger::Rising);
    QCOMPARE(copy.n, 3);
}

// 规则启动流程时，触发的那一行和取到的值传进流程：${TRIGGER_LINE}、${TRIGGER_VALUE}
void TestAutomation::triggerValuesReachFlow()
{
    RuleEngine engine;
    engine.setRules({makeRule(R"({"id": "get", "startFlow": "Reply",
        "extract": {"mode": "after_keyword", "keyword": "GET"}, "condition": {"op": "exists"}})")});
    QSignalSpy spy(&engine, &RuleEngine::triggered);
    engine.feedLine("GET 12");
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.at(0).at(2).toString(), QString("GET 12"));
    QCOMPARE(spy.at(0).at(3).toString(), QString("12"));

    // 配置里用 ${TRIGGER_VALUE} 不算「变量没有定义」
    AutomationStore store;
    QStringList errors;
    const QJsonObject replyConfig = QJsonDocument::fromJson(R"({"flows": [{"id": "Reply", "steps": [
        {"type": "send", "data": "ACK ${TRIGGER_VALUE}"},
        {"type": "log", "message": "收到 ${TRIGGER_LINE}"}]}]})").object();
    QVERIFY2(store.load(replyConfig, nullptr, &errors), qPrintable(errors.join('\n')));

    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    FakeDevice device(runner);
    QStringList log;
    connect(&runner, &FlowRunner::logMessage, &runner, [&log](const QString &m) { log.append(m); });
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Reply", 0, "GET 12", "12"));
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(device.received, (QList<QByteArray>{"ACK 12\r\n"}));
    QVERIFY(log.contains("收到 GET 12"));

    // 手动运行：是空的
    QVERIFY(runner.start("Reply"));
    QTRY_COMPARE(finished.size(), 2);
    QCOMPARE(device.received.last(), QByteArray("ACK \r\n"));
}

// 连接后自动运行：读写 JSON；流程不存在报错；延时范围
void TestAutomation::onConnectConfig()
{
    AutomationStore store;
    QStringList errors;
    const QJsonObject config = QJsonDocument::fromJson(R"({"onConnect": {"flow": "Boot", "delayMs": 500},
        "flows": [{"id": "Boot", "steps": [{"type": "log", "message": "hi"}]}]})").object();
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.onConnectFlow(), QString("Boot"));
    QCOMPARE(store.onConnectDelayMs(), 500);
    QCOMPARE(store.toJson().value("onConnect").toObject(), (QJsonObject{{"flow", "Boot"}, {"delayMs", 500}}));
    QVERIFY(schemaErrors(store.toJson()).isEmpty());

    store.setOnConnect("Missing", 100);  // 不存在的流程当成不自动运行
    QVERIFY(store.onConnectFlow().isEmpty());
    QVERIFY(!store.toJson().contains("onConnect"));

    AutomationStore bad;
    const QJsonObject missingFlow = QJsonDocument::fromJson(R"({"onConnect": {"flow": "Nope"}, "flows": []})").object();
    QVERIFY(!bad.load(missingFlow, nullptr, &errors));
    QVERIFY(errors.join(' ').contains("Nope"));
    const QJsonObject negativeDelay = QJsonDocument::fromJson(R"({"onConnect": {"flow": "Boot", "delayMs": -1},
        "flows": [{"id": "Boot", "steps": [{"type": "log", "message": "hi"}]}]})").object();
    QVERIFY(!bad.load(negativeDelay, nullptr, &errors));
}

// 「设变量」勾了算式：用 JavaScript 算(变量名直接写，ch() 读通道)，结果存成文字；写错了流程失败
void TestAutomation::setStepCalculates()
{
    FlowRunner runner;
    runner.setVariables({{"N", "4"}, {"VERSION", "1.2"}});
    runner.setChannelReader(fakeChannel("温度", {{0, 85.5}}));
    const QList<Flow> flows = makeFlows(R"json([{"id": "Calc", "steps": [
        {"type": "set", "name": "N", "value": "N + 1", "calc": true},
        {"type": "set", "name": "HALF", "value": "${N} / 2", "calc": true},
        {"type": "set", "name": "HOT", "value": "ch(\"温度\") > 80", "calc": true},
        {"type": "set", "name": "TAG", "value": "\"fw-\" + VERSION", "calc": true},
        {"type": "set", "name": "TEXT", "value": "${N}+1"},
        {"type": "log", "message": "${N} ${HALF} ${HOT} ${TAG} ${TEXT}"}]}])json");
    runner.setFlows(flows);
    QStringList log;
    QCOMPARE(runFlow(runner, "Calc", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("5 2.5 true fw-1.2 5+1"), qPrintable(log.join('\n')));  // 不勾算式还是文字

    // 写错了 / 死循环：流程失败，说清楚是哪个变量的算式
    FlowRunner bad;
    bad.setFlows(makeFlows(R"json([{"id": "Bad", "steps": [{"type": "set", "name": "X", "value": "1 +", "calc": true}]},
        {"id": "Loop", "steps": [{"type": "set", "name": "X", "value": "while (true) {}", "calc": true}]}])json"));
    QStringList badLog;
    QCOMPARE(runFlow(bad, "Bad", &badLog), FlowRunner::Result::Failed);
    QVERIFY2(badLog.join('\n').contains("变量 X 的算式"), qPrintable(badLog.join('\n')));
    {
        const StrictScriptTimeout strict;  // 死循环：100 ms 打断
        QCOMPARE(runFlow(bad, "Loop", &badLog), FlowRunner::Result::Failed);
    }

    // 读写 JSON：calc 存下来；算式空的不行
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonObject{{"type", "set"}, {"name", "N"}, {"value", "N+1"}, {"calc", true}}, step, "s", &error));
    QVERIFY(step.calc);
    QCOMPARE(step.toJson().value("calc").toBool(), true);
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "set"}, {"name", "N"}, {"value", " "}, {"calc", true}}, step, "s", &error));
}

// 保留的变量：流程之间不重置、写回配置(重新读配置也在)；普通变量每次从初值开始
void TestAutomation::keptVariablesSurviveRuns()
{
    AutomationStore store;
    QStringList errors;
    const QJsonObject config = QJsonDocument::fromJson(R"({
        "variables": {"COUNT": {"value": "0", "keep": true}, "PLAIN": "0"},
        "flows": [{"id": "Count", "steps": [
            {"type": "set", "name": "COUNT", "value": "COUNT + 1", "calc": true},
            {"type": "set", "name": "PLAIN", "value": "PLAIN + 1", "calc": true},
            {"type": "log", "message": "${COUNT} ${PLAIN}"}]}]})").object();
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QVERIFY(store.isKept("COUNT"));
    QVERIFY(!store.isKept("PLAIN"));
    QVERIFY(schemaErrors(store.toJson()).isEmpty());

    // 跟主窗口一样接上：引擎改了保留的变量 → 写回配置
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    runner.setKeptVariables(store.keptVariables());
    QSignalSpy shown(&store, &AutomationStore::keptValueChanged);
    connect(&runner, &FlowRunner::keptVariableChanged, &store, &AutomationStore::updateKeptValue);

    QStringList log;
    QCOMPARE(runFlow(runner, "Count", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("1 1"));
    QCOMPARE(runFlow(runner, "Count", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("2 1"), qPrintable(log.join('\n')));  // COUNT 接着数，PLAIN 每次从 0 开始
    QCOMPARE(store.variables().value("COUNT"), QString("2"));
    QCOMPARE(shown.size(), 2);

    // 存出去再读回来(重启、换方案)：还是 2，还是保留的
    const QJsonObject saved = store.toJson();
    QCOMPARE(saved.value("variables").toObject().value("COUNT").toObject(), (QJsonObject{{"value", "2"}, {"static", true}}));  // 旧写法 keep 读进来，存成 static
    AutomationStore reloaded;
    QVERIFY(reloaded.load(saved, nullptr, &errors));
    QCOMPARE(reloaded.variables().value("COUNT"), QString("2"));
    QVERIFY(reloaded.isKept("COUNT"));

    // 普通变量不会被 updateKeptValue 改
    store.updateKeptValue("PLAIN", "9");
    QCOMPARE(store.variables().value("PLAIN"), QString("0"));
}

void TestAutomation::ruleTriggerModes()
{
    const QStringList lines = {"T=85", "T=90", "T=70", "T=81", "T=82", "T=83"};
    //                          满足    满足    不满足   满足    满足    满足

    RuleEngine every;
    every.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool",
        "extract": {"mode": "after_keyword", "keyword": "T"}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(every, lines), (QList<int>{1, 2, 2, 3, 4, 5}));

    // 累计 3 次触发一次，然后重新数：第 3 个满足(T=81)、第 6 个满足(还没有)
    RuleEngine count;
    count.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "count", "n": 3},
        "extract": {"mode": "after_keyword", "keyword": "T"}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(count, lines), (QList<int>{0, 0, 0, 1, 1, 1}));

    // 连续 3 次：T=70 打断了前面两次，后面 81、82、83 连着三次才触发
    RuleEngine consecutive;
    consecutive.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "consecutive", "n": 3},
        "extract": {"mode": "after_keyword", "keyword": "T"}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(consecutive, lines), (QList<int>{0, 0, 0, 0, 0, 1}));

    // 触发时带上规则编号、流程名和那一行
    QSignalSpy spy(&every, &RuleEngine::triggered);
    every.feedLine("T=99");
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QString("hot"));
    QCOMPARE(spy.at(0).at(1).toString(), QString("Cool"));
    QCOMPARE(spy.at(0).at(2).toString(), QString("T=99"));
}

// 设备中间夹着别的输出：既不算满足，也不打断"连续"
void TestAutomation::ruleIgnoresUnrelatedLines()
{
    // 关键字是"在这一行里找这段文字"，太短会误中别的行(比如 "T" 会找到 "BOOT" 里的 T)，所以用 TEMP
    RuleEngine engine;
    engine.setRules({makeRule(R"({"id": "hot", "startFlow": "Cool", "trigger": {"mode": "consecutive", "n": 2},
        "extract": {"mode": "after_keyword", "keyword": "TEMP"}, "condition": {"op": ">", "expected": 80}})")});
    QCOMPARE(feed(engine, {"TEMP=85", "BOOT OK", "speed 1500", "TEMP=86"}), (QList<int>{0, 0, 0, 1}));

    // 停用的规则不触发
    Rule disabled = engine.rules().first();
    disabled.enabled = false;
    engine.setRules({disabled});
    QCOMPARE(feed(engine, {"TEMP=85", "TEMP=86"}), (QList<int>{0, 0}));
}

// 需求 4.3：设备每次重启都打印 CRC，烧录流程不能被一遍遍启动
void TestAutomation::ruleOnceAndBusy()
{
    RuleEngine engine;
    engine.setRules({makeRule(R"({"id": "upgrade", "startFlow": "DeviceUpgrade", "trigger": {"mode": "once"},
        "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
        "condition": {"op": "!=", "expected": "0x1234", "compare": "number"}})")});

    const QStringList boots = {"INV Flash CRC :0xb76a", "INV Flash CRC :0xb76a", "INV Flash CRC :0xb76a"};
    QCOMPARE(feed(engine, boots), (QList<int>{1, 1, 1}));  // once：只触发第一次

    engine.reset();  // 重新连接设备：又可以触发了
    QCOMPARE(feed(engine, boots.mid(0, 1)), (QList<int>{1}));

    // 不带 once、但有流程在跑：只记 suppressed，不触发也不计数
    engine.setRules({makeRule(R"({"id": "upgrade", "startFlow": "DeviceUpgrade",
        "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"}, "condition": {"op": "exists"}})")});
    QSignalSpy suppressed(&engine, &RuleEngine::suppressed);
    engine.setBusy(true);
    QCOMPARE(feed(engine, boots), (QList<int>{0, 0, 0}));
    QCOMPARE(suppressed.size(), 3);
    QVERIFY(suppressed.at(0).at(1).toString().contains("DeviceUpgrade"));
    engine.setBusy(false);
    QCOMPARE(feed(engine, boots.mid(0, 1)), (QList<int>{1}));
}

// 设备在 CRC 和冒号之间有两个空格，按位置取到的是 ":0xb76"：不是数字比较不了，
// 规则不触发，但要发 cannotEvaluate 说出原因，不能默默地没反应
void TestAutomation::ruleReportsUnevaluableValue()
{
    RuleEngine engine;
    // 正则里的 (.{6})" 会提前结束 R"(...)"，所以用 R"re(...)re"
    engine.setRules({makeRule(R"re({"id": "crc", "name": "CRC", "startFlow": "Write",
        "extract": {"mode": "regex", "pattern": "INV Flash CRC.{2}(.{6})"},
        "condition": {"op": "!=", "expected": "0x1234", "compare": "number"}})re")});
    QSignalSpy problems(&engine, &RuleEngine::cannotEvaluate);

    QCOMPARE(feed(engine, {"INV Flash CRC  :0xb76a"}), (QList<int>{0}));
    QCOMPARE(problems.size(), 1);
    QCOMPARE(problems.at(0).at(0).toString(), QString("crc"));
    QVERIFY(problems.at(0).at(1).toString().contains("\":0xb76\" 不是数字"));

    // 取到的是数字：照常比较，不报
    QCOMPARE(feed(engine, {"INV Flash CRC :0xb76a", "INV Flash CRC :0x1234"}), (QList<int>{1, 1}));
    QCOMPARE(problems.size(), 1);
}

void TestAutomation::ruleConfigErrors()
{
    auto error = [](const char *json) {
        Rule rule;
        QString message;
        const bool ok = Rule::fromJson(QJsonDocument::fromJson(json).object(), rule, &message);
        return ok ? QString() : message;
    };
    QVERIFY(error(R"({"startFlow": "A", "condition": {"op": "exists"}})").contains("id"));
    QVERIFY(error(R"({"id": "r", "condition": {"op": "exists"}})").contains("startFlow"));
    QVERIFY(error(R"({"id": "r", "startFlow": "A", "condition": {"op": "=="}, "extract": {"mode": "nope"}})").contains("提取方式"));
    QVERIFY(error(R"({"id": "r", "startFlow": "A", "condition": {"op": "?"}})").contains("条件"));
    QVERIFY(error(R"({"id": "r", "startFlow": "A", "condition": {"op": "exists"}, "trigger": {"mode": "twice"}})").contains("触发方式"));
    QVERIFY(error(R"({"id": "r", "startFlow": "A", "condition": {"op": "exists"}, "trigger": {"mode": "count", "n": 0}})").contains("n"));

    // 存出来再读回去不变
    const Rule original = makeRule(R"({"id": "r", "name": "过热", "startFlow": "Cool", "trigger": {"mode": "consecutive", "n": 3, "once": true},
        "extract": {"mode": "after_keyword", "keyword": "T"}, "condition": {"op": ">", "expected": 80}})");
    Rule copy;
    QVERIFY(Rule::fromJson(original.toJson(), copy, nullptr));
    QCOMPARE(copy.name, QString("过热"));
    QCOMPARE(copy.trigger, Rule::Trigger::Consecutive);
    QCOMPARE(copy.n, 3);
    QCOMPARE(copy.once, true);
    QCOMPARE(copy.extract.keyword, QString("T"));
    QCOMPARE(copy.condition.expected, QString("80"));
}

void TestAutomation::flowSendAndWait()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Hello", "steps": [
        {"type": "send", "data": "ping"},
        {"type": "wait", "match": "pong", "timeoutMs": 500},
        {"type": "log", "message": "设备在线"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("ping\r\n", {"boot...", "pong"});

    QStringList log;
    QCOMPARE(runFlow(runner, "Hello", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received, (QList<QByteArray>{"ping\r\n"}));
    QVERIFY(log.contains("等到：pong"));
    QVERIFY(log.contains("设备在线"));
    QVERIFY(!runner.isRunning());
}

// 等待通道值：每来一帧判断一次，等到了存进变量；判断步骤看最新值；文字行不会让它误满足
void TestAutomation::flowWaitsForChannelValue()
{
    QMap<qint64, double> temps{{0, 70}, {1, 75}};
    FlowRunner runner;
    runner.setChannelReader([&temps](const QString &channel, qint64 frame) -> std::optional<double> {
        return fakeChannel("温度", temps)(channel, frame);
    });
    runner.setFlows(makeFlows(R"json([{"id": "Heat", "steps": [
        {"type": "wait", "extract": {"mode": "channel", "channel": "温度"},
         "condition": {"op": ">", "expected": 80}, "timeoutMs": 2000, "saveAs": "T"},
        {"type": "if", "extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": "<", "expected": 100},
         "then": [{"type": "log", "message": "偏高 ${T}"}], "else": [{"type": "log", "message": "过热"}]}]}])json"));
    QSignalSpy logs(&runner, &FlowRunner::logMessage);
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Heat"));
    runner.feedFrames(0, 2);       // 70、75：不满足
    runner.feedLine("温度 = 99");   // 文字行不算
    QVERIFY(runner.isRunning());
    temps.insert(2, 82.5);
    runner.feedFrames(2, 1);
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);
    QStringList log;
    for (const auto &args : logs)
        log << args.at(0).toString();
    QVERIFY2(log.contains("等到：温度 = 82.5"), qPrintable(log.join('\n')));
    QVERIFY2(log.contains("偏高 82.5"), qPrintable(log.join('\n')));

    // 读不到通道(还没有这个通道)：判断步骤当成"字段不存在"，走 else
    FlowRunner missing;
    missing.setFlows(makeFlows(R"json([{"id": "Check", "steps": [
        {"type": "if", "extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": "<", "expected": 100},
         "then": [{"type": "log", "message": "正常"}], "else": [{"type": "log", "message": "没有温度"}]}]}])json"));
    QStringList missingLog;
    QCOMPARE(runFlow(missing, "Check", &missingLog), FlowRunner::Result::Success);
    QVERIFY(missingLog.contains("没有温度"));
}

// 组合条件：判断 / 等待 / 循环里多个条件「全部满足」(and)或「任一满足」(or)，不用写 JavaScript
void TestAutomation::flowConditionGroups()
{
    // 判断：两个变量都满足才走 then；任一满足就走 then
    FlowRunner runner;
    runner.setVariables({{"V", "3.5"}, {"MODE", "auto"}});
    runner.setFlows(makeFlows(R"json([{"id": "All", "steps": [
        {"type": "if", "variable": "V", "condition": {"op": ">", "expected": "3.2"},
         "and": [{"variable": "MODE", "condition": {"op": "==", "expected": "manual"}}],
         "then": [{"type": "log", "message": "全部满足"}], "else": [{"type": "log", "message": "并非全部满足"}]},
        {"type": "if", "variable": "V", "condition": {"op": ">", "expected": "3.2"},
         "or": [{"variable": "MODE", "condition": {"op": "==", "expected": "manual"}}],
         "then": [{"type": "log", "message": "任一满足"}], "else": [{"type": "log", "message": "都不满足"}]}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "All", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("并非全部满足") && log.contains("任一满足"), qPrintable(log.join('\n')));
    QVERIFY2(log.join('\n').contains(QStringLiteral("变量 V(3.5) > \"3.2\" 并且 变量 MODE(auto) == \"manual\"")),
             qPrintable(log.join('\n')));

    // 等待：等 OK 或者 ERROR，存下的是满足的那一行，后面再判断
    FlowRunner waiter;
    waiter.setFlows(makeFlows(R"json([{"id": "Ask", "steps": [
        {"type": "send", "data": "run"},
        {"type": "wait", "match": "OK", "or": [{"match": "ERROR"}], "timeoutMs": 500, "saveAs": "R"},
        {"type": "if", "variable": "R", "condition": {"op": "contains", "expected": "ERROR"},
         "then": [{"type": "return", "result": "fail", "message": "设备报错"}]}]}])json"));
    FakeDevice device(waiter);
    device.replies.insert("run\r\n", {"busy", "ERROR 3"});
    QCOMPARE(runFlow(waiter, "Ask"), FlowRunner::Result::Failed);
    device.replies.insert("run\r\n", {"OK"});
    QCOMPARE(runFlow(waiter, "Ask"), FlowRunner::Result::Success);

    // 等待里混用通道和文字行(或者)：来一帧满足的通道值也算等到；并且：一行满足、通道最新值也满足才算
    QMap<qint64, double> temps{{0, 70}};
    FlowRunner mixed;
    mixed.setChannelReader([&temps](const QString &channel, qint64 frame) -> std::optional<double> {
        return fakeChannel("温度", temps)(channel, frame);
    });
    mixed.setFlows(makeFlows(R"json([
        {"id": "Any", "steps": [{"type": "wait", "match": "DONE", "timeoutMs": 2000, "saveAs": "W",
            "or": [{"extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">", "expected": 80}}]},
            {"type": "log", "message": "W=${W}"}]},
        {"id": "Both", "steps": [{"type": "wait", "match": "READY", "timeoutMs": 2000,
            "and": [{"extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": "<", "expected": 50}}]}]}])json"));
    QSignalSpy logs(&mixed, &FlowRunner::logMessage);
    QSignalSpy finished(&mixed, &FlowRunner::finished);
    QVERIFY(mixed.start("Any"));
    mixed.feedFrames(0, 1);
    mixed.feedLine("busy");
    QVERIFY(mixed.isRunning());
    temps.insert(1, 85);
    mixed.feedFrames(1, 1);
    QCOMPARE(finished.size(), 1);
    QStringList mixedLog;
    for (const auto &args : logs)
        mixedLog << args.at(0).toString();
    QVERIFY2(mixedLog.contains("W=85"), qPrintable(mixedLog.join('\n')));

    QVERIFY(mixed.start("Both"));
    mixed.feedLine("READY");  // 温度最新 85：不满足
    temps.insert(2, 40);
    mixed.feedFrames(2, 1);   // 按帧时看一行的条件不满足：还在等
    QVERIFY(mixed.isRunning());
    mixed.feedLine("READY");
    QCOMPARE(finished.size(), 2);
    QCOMPARE(finished.last().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);

    // 循环：until 用组合条件
    FlowRunner loop;
    loop.setVariables({{"N", "0"}, {"STOP", ""}});
    loop.setFlows(makeFlows(R"json([{"id": "L", "steps": [
        {"type": "repeat", "times": 10, "until": {"variable": "N", "condition": {"op": ">=", "expected": "3"},
            "or": [{"variable": "STOP", "condition": {"op": "==", "expected": "1"}}]},
         "steps": [{"type": "set", "name": "N", "value": "N + 1", "calc": true}]},
        {"type": "log", "message": "N=${N}"}]}])json"));
    QStringList loopLog;
    QCOMPARE(runFlow(loop, "L", &loopLog), FlowRunner::Result::Success);
    QVERIFY2(loopLog.contains("N=3"), qPrintable(loopLog.join('\n')));

    // JSON 往返、代码视图往返
    const QList<Flow> flows = makeFlows(R"json([{"id": "R", "steps": [
        {"type": "wait", "match": "OK", "or": [{"match": "ERROR"},
            {"extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">", "expected": "80"}}], "timeoutMs": 500},
        {"type": "if", "variable": "V", "condition": {"op": ">", "expected": "3.2", "compare": "number"},
         "and": [{"extract": {"mode": "after_keyword", "keyword": "CRC"}, "condition": {"op": "!=", "expected": "${T}"}}],
         "then": [{"type": "log", "message": "a"}]},
        {"type": "repeat", "while": {"variable": "N", "condition": {"op": "<", "expected": "5"},
            "and": [{"variable": "M", "condition": {"op": "exists"}}]}, "steps": [{"type": "break"}]}]}])json");
    Flow again;
    QString error;
    QVERIFY2(Flow::fromJson(flows.first().toJson(), again, &error), qPrintable(error));
    QCOMPARE(again.toJson(), flows.first().toJson());
    QCOMPARE(again.steps[0].moreChecks.size(), size_t(2));
    QVERIFY(again.steps[0].anyCheck && !again.steps[1].anyCheck);
    const QString code = FlowCode::format(flows.first());
    QVERIFY2(code.contains(QStringLiteral("wait contains \"OK\" or contains \"ERROR\" or channel(\"温度\") > \"80\"")), qPrintable(code));
    QVERIFY2(code.contains(QStringLiteral("if var V > \"3.2\" number and after(\"CRC\", 0) != \"${T}\" {")), qPrintable(code));
    Flow parsed;
    int line = 0;
    QVERIFY2(FlowCode::parse(code, &parsed, &error, &line), qPrintable(error + "\n" + code));
    QCOMPARE(parsed.toJson(), flows.first().toJson());
    QVERIFY(!FlowCode::parse(QStringLiteral("flow X {\n    if var A == \"1\" and var B == \"2\" or var C == \"3\" {\n    }\n}\n"),
                             &parsed, &error, &line));
    QVERIFY2(error.contains("and") && error.contains("or") && line == 2, qPrintable(error));

    // 写错了：and、or 同时写；跟 expr / bytes 一起写；空数组；项不是条件
    auto stepError = [](const char *json) {
        Step step;
        QString why;
        if (Step::fromJson(QJsonDocument::fromJson(json).object(), step, "第 1 步", &why))
            return QString();
        return why;
    };
    QVERIFY(stepError(R"({"type": "if", "variable": "A", "condition": {"op": "exists"}, "and": [{"variable": "B", "condition": {"op": "exists"}}],
        "or": [{"variable": "C", "condition": {"op": "exists"}}]})").contains(QStringLiteral("只能写一种")));
    QVERIFY(stepError(R"({"type": "if", "expr": "true", "or": [{"variable": "C", "condition": {"op": "exists"}}]})").contains("expr"));
    QVERIFY(stepError(R"({"type": "wait", "bytes": "79", "or": [{"match": "x"}]})").contains("bytes"));
    QVERIFY(stepError(R"({"type": "wait", "match": "OK", "or": []})").contains("or"));
    QVERIFY(stepError(R"({"type": "wait", "match": "OK", "and": [{"op": "=="}]})").contains(QStringLiteral("第 1 项")));
}

// 提示音：引擎发出放哪个、放多久，不等声音放完，接着走下一步
void TestAutomation::flowSoundStep()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Done", "steps": [
        {"type": "sound"},
        {"type": "sound", "sound": "我的铃声.mp3", "durationMs": 3000},
        {"type": "log", "message": "放完了"}]}])json"));
    QSignalSpy sounds(&runner, &FlowRunner::soundRequested);
    QStringList log;
    QCOMPARE(runFlow(runner, "Done", &log), FlowRunner::Result::Success);
    QCOMPARE(sounds.size(), 2);
    QCOMPARE(sounds.at(0).at(0).toString(), QString("done"));  // 不写 sound 默认「完成」
    QCOMPARE(sounds.at(0).at(1).toInt(), 0);                   // 不写时长：放一遍
    QCOMPARE(sounds.at(1).at(0).toString(), QString("我的铃声.mp3"));
    QCOMPARE(sounds.at(1).at(1).toInt(), 3000);
    QVERIFY(log.contains("放完了"));

    // 存回 JSON：放一遍时不写 durationMs
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonObject{{"type", "sound"}, {"sound", "chime"}}, step, "第 1 步", &error));
    QCOMPARE(step.toJson(), (QJsonObject{{"type", "sound"}, {"sound", "chime"}}));
    // 时长不能是负数、不能超过 10 分钟；声音名字不能是空的
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "sound"}, {"durationMs", -1}}, step, "第 1 步", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "sound"}, {"durationMs", 700000}}, step, "第 1 步", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "sound"}, {"sound", ""}}, step, "第 1 步", &error));
}

// 设备前两次没反应，第三次才回：重试时重发
void TestAutomation::flowRetryAndResend()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "ThreeTimes", "steps": [{"type": "send", "data": "f"},
            {"type": "wait", "match": "C", "timeoutMs": 40, "retries": 2, "resend": true}]},
        {"id": "TwoTimes", "steps": [{"type": "send", "data": "f"},
            {"type": "wait", "match": "C", "timeoutMs": 40, "retries": 1, "resend": true}]},
        {"id": "GiveUpAndGoOn", "steps": [{"type": "send", "data": "f"},
            {"type": "wait", "match": "C", "timeoutMs": 40, "onTimeout": "continue"},
            {"type": "log", "message": "没等到也继续"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("f\r\n", {"C"});

    device.ignoreFirst = 2;
    QCOMPARE(runFlow(runner, "ThreeTimes"), FlowRunner::Result::Success);
    QCOMPARE(device.received.size(), 3);  // 发了一次，重发了两次

    device.received.clear();
    device.ignoreFirst = 2;
    QCOMPARE(runFlow(runner, "TwoTimes"), FlowRunner::Result::Timeout);  // 只能等两次，不够
    QCOMPARE(device.received.size(), 2);

    device.ignoreFirst = 5;
    QStringList log;
    QCOMPARE(runFlow(runner, "GiveUpAndGoOn", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("没等到也继续"));
}

// 运行监视：等回复时写出在等什么、已等多久 / 超时、第几次、共多久；失败记下停在最外层第几步，
// 可以从那一步重跑(前面的跳过)，从不存在的步开始不行
void TestAutomation::flowMonitorAndResume()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Upgrade", "steps": [
        {"type": "send", "data": "hello"},
        {"type": "wait", "match": "READY", "timeoutMs": 300, "retries": 1, "resend": true},
        {"type": "send", "data": "go"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("hello\r\n", {"READY"});
    device.ignoreFirst = 1;  // 第一次没回：要重试
    QVERIFY(runner.monitorText().isEmpty());
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Upgrade"));
    const QString text = runner.monitorText();
    QVERIFY2(text.contains(QStringLiteral("READY")) && text.contains(QStringLiteral(" / 0.3 s"))
                 && text.contains(QStringLiteral("第 1/2 次")) && text.contains(QStringLiteral("共 ")),
             qPrintable(text));
    const auto waiting = runner.taskProgress();
    QCOMPARE(waiting.activity, QStringLiteral("等待设备数据"));
    QVERIFY(waiting.remainingMs >= 0 && waiting.remainingMs <= 300);
    QVERIFY(finished.wait(3000));
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);
    QCOMPARE(runner.lastFailedStep(), -1);
    QVERIFY(runner.taskProgress().activity.isEmpty());

    // 设备不回：停在第 2 步(下标 1)超时
    device.received.clear();
    device.ignoreFirst = 5;
    QCOMPARE(runFlow(runner, "Upgrade"), FlowRunner::Result::Timeout);
    QCOMPARE(runner.lastFailedStep(), 1);
    QCOMPARE(runner.lastFailedFlow(), QStringLiteral("Upgrade"));

    // 从第 3 步(下标 2)重跑：不再发 hello
    device.received.clear();
    device.ignoreFirst = 0;
    QSignalSpy logs(&runner, &FlowRunner::logMessage);
    QSignalSpy again(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Upgrade", 0, QString(), QString(), 2));
    QVERIFY(!again.isEmpty() || again.wait(3000));  // 只剩一步发送：start 里当场就跑完了
    QCOMPARE(device.received, QList<QByteArray>({"go\r\n"}));
    QVERIFY(logs.at(0).at(0).toString().contains(QStringLiteral("从第 3 步")));
    QVERIFY(!runner.start("Upgrade", 0, QString(), QString(), 9));
    QVERIFY(!runner.start("Upgrade", 0, QString(), QString(), -1));
}

// if 拿"最近等到的那一行"判断
void TestAutomation::flowIfBranch()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Check", "steps": [
        {"type": "send", "data": "info"},
        {"type": "wait", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
                         "condition": {"op": "exists"}, "timeoutMs": 500},
        {"type": "if", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
                       "condition": {"op": "!=", "expected": "0x1234", "compare": "number"},
                       "then": [{"type": "log", "message": "需要升级"}],
                       "else": [{"type": "log", "message": "跳过升级"}]}]}])json"));
    FakeDevice device(runner);

    device.replies.insert("info\r\n", {"INV EEPROM CRC :0x0001", "INV Flash CRC :0xb76a"});
    QStringList log;
    QCOMPARE(runFlow(runner, "Check", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("需要升级"));
    QVERIFY(!log.contains("跳过升级"));

    device.replies.insert("info\r\n", {"INV Flash CRC :0x1234"});
    log.clear();
    QCOMPARE(runFlow(runner, "Check", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("跳过升级"));
}

void TestAutomation::flowSubflowResults()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Broken", "steps": [{"type": "return", "result": "fail", "message": "握手失败"}]},
        {"id": "Strict", "steps": [{"type": "call", "flow": "Broken"}, {"type": "log", "message": "不该走到这"}]},
        {"id": "Tolerant", "steps": [{"type": "call", "flow": "Broken", "onFail": "continue"},
                                     {"type": "log", "message": "子流程失败了也继续"}]},
        {"id": "Outer", "steps": [{"type": "call", "flow": "Strict"}]}])json"));

    QStringList log;
    QCOMPARE(runFlow(runner, "Strict", &log), FlowRunner::Result::Failed);
    QVERIFY(!log.contains("不该走到这"));

    log.clear();
    QCOMPARE(runFlow(runner, "Tolerant", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("子流程失败了也继续"));

    // 失败一层层往外传：Broken → Strict → Outer
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QCOMPARE(runFlow(runner, "Outer"), FlowRunner::Result::Failed);
    QCOMPARE(finished.at(0).at(1).toString(), QString("握手失败"));
}

// 需求文档 5.3 的例子(文件传输先用"等确认"代替)
void TestAutomation::flowRequirementExample()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "DeviceUpgrade", "name": "设备升级", "steps": [
            {"type": "send", "data": "info"},
            {"type": "wait", "id": "读 CRC", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
                             "condition": {"op": "exists"}, "timeoutMs": 500},
            {"type": "if", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
                           "condition": {"op": "!=", "expected": "0x1234", "compare": "number"},
                           "then": [{"type": "call", "flow": "FlashUpgrade"}],
                           "else": [{"type": "log", "message": "Flash 正常，跳过"}]},
            {"type": "log", "message": "升级流程结束"}]},
        {"id": "FlashUpgrade", "name": "Flash 升级", "steps": [
            {"type": "send", "data": "f"},
            {"type": "wait", "id": "等待握手", "match": "C", "timeoutMs": 500, "retries": 2, "resend": true},
            {"type": "send", "data": "AA 55", "format": "hex"},
            {"type": "wait", "match": "BURN OK", "timeoutMs": 500},
            {"type": "return", "result": "success"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("info\r\n", {"INV Flash CRC :0xb76a"});
    device.replies.insert("f\r\n", {"C"});
    device.replies.insert(QByteArray("\xAA\x55", 2), {"BURN OK"});

    QStringList paths;
    connect(&runner, &FlowRunner::stepChanged, this, [&paths](const QString &path) { paths.append(path); });
    QStringList log;
    QCOMPARE(runFlow(runner, "DeviceUpgrade", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received, (QList<QByteArray>{"info\r\n", "f\r\n", QByteArray("\xAA\x55", 2)}));
    QVERIFY(log.contains("调用子流程「Flash 升级」"));
    QVERIFY(log.contains("发送：AA 55"));
    QVERIFY(log.contains("升级流程结束"));
    QVERIFY(paths.contains("设备升级 › Flash 升级 › 等待握手"));  // 界面上显示当前在哪一步
}

// 需求 6："避免上一阶段的旧数据被误判为当前阶段响应"：延时期间来的 OK 不算
void TestAutomation::flowIgnoresStaleLines()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Stale", "steps": [
        {"type": "send", "data": "ping"},
        {"type": "delay", "ms": 60},
        {"type": "wait", "match": "OK", "timeoutMs": 60}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("ping\r\n", {"OK"});  // 5 ms 后就回了，那时还在延时
    QCOMPARE(runFlow(runner, "Stale"), FlowRunner::Result::Timeout);
}

// 回复快到"发送的信号还没返回就来了"，也不能错过
void TestAutomation::flowFastReplyNotMissed()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Fast", "steps": [
        {"type": "send", "data": "ping"}, {"type": "wait", "match": "pong", "timeoutMs": 200}]}])json"));
    FakeDevice device(runner);
    device.immediate = true;
    device.replies.insert("ping\r\n", {"pong"});
    QCOMPARE(runFlow(runner, "Fast"), FlowRunner::Result::Success);
}

void TestAutomation::flowStop()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Long", "steps": [{"type": "wait", "match": "never", "timeoutMs": 5000}]}])json"));
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Long"));
    QVERIFY(!runner.start("Long"));  // 同一时间只跑一个
    QTimer::singleShot(20, &runner, [&runner] { runner.stop(); });
    QVERIFY(finished.wait(1000));
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);
    QTest::qWait(50);
    QCOMPARE(finished.size(), 1);  // 停了以后定时器不会再响
    QVERIFY(!runner.isRunning());
    QVERIFY(!runner.start("NoSuchFlow"));
}

// send 引用指令台里的指令(按编号)
void TestAutomation::flowCommandReference()
{
    CommandStore commands;
    Command hello;
    hello.id = "cmd-hello";
    hello.content = "AA 01";
    hello.format = Command::Format::Hex;
    commands.add(hello);

    FlowRunner runner;
    runner.setCommandStore(&commands);
    runner.setFlows(makeFlows(R"json([
        {"id": "UseCommand", "steps": [{"type": "send", "command": "cmd-hello"}]},
        {"id": "Missing", "steps": [{"type": "send", "command": "cmd-gone"}]}])json"));
    FakeDevice device(runner);

    QCOMPARE(runFlow(runner, "UseCommand"), FlowRunner::Result::Success);
    QCOMPARE(device.received, (QList<QByteArray>{QByteArray("\xAA\x01", 2)}));
    QCOMPARE(runFlow(runner, "Missing"), FlowRunner::Result::Failed);
}

void TestAutomation::flowParseErrors()
{
    auto error = [](const char *json) {
        Flow flow;
        QString message;
        return Flow::fromJson(QJsonDocument::fromJson(json).object(), flow, &message) ? QString() : message;
    };
    QVERIFY(error(R"json({"steps": []})json").contains("id"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "jump"}]})json").contains("步骤类型"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "send"}]})json").contains("发送内容"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "send", "data": "GG", "format": "hex"}]})json").contains("十六进制"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "wait", "match": "C", "timeoutMs": 0}]})json").contains("timeoutMs"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "wait"}]})json").contains("等待条件"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "delay"}]})json").contains("ms"));
    QVERIFY(error(R"json({"id": "A", "steps": [{"type": "call"}]})json").contains("flow"));

    // 出错位置写清楚：哪个流程、第几步、在哪个分支里
    const QString nested = error(R"json({"id": "Main", "steps": [{"type": "log"},
        {"type": "if", "condition": {"op": "exists"}, "then": [{"type": "wait", "match": "C", "retries": -1}]}]})json");
    QVERIFY2(nested.contains("流程「Main」第 2 步") && nested.contains("then 第 1 步") && nested.contains("retries"),
             qPrintable(nested));

    // 存出来再读回去，再存一次，两次一样
    const QList<Flow> flows = makeFlows(R"json([{"id": "Round", "name": "来回", "steps": [
        {"type": "send", "data": "f", "lineEnding": "\n"},
        {"type": "wait", "match": "C", "timeoutMs": 300, "retries": 2, "resend": true, "onTimeout": "continue"},
        {"type": "if", "condition": {"op": "exists"}, "then": [{"type": "call", "flow": "X", "onFail": "continue"}],
         "else": [{"type": "return", "result": "fail", "message": "不行"}]},
        {"type": "delay", "ms": 10}]}])json");
    Flow copy;
    QVERIFY(Flow::fromJson(flows.first().toJson(), copy, nullptr));
    QCOMPARE(copy.toJson(), flows.first().toJson());
}

void TestAutomation::flowValidation()
{
    // 没问题的
    QVERIFY(validateFlows(makeFlows(R"json([{"id": "A", "steps": [{"type": "call", "flow": "B"}]},
                                            {"id": "B", "steps": []}])json"), nullptr).isEmpty());

    auto problems = [](const char *json, const CommandStore *commands = nullptr) {
        return validateFlows(makeFlows(json), commands).join('\n');
    };
    QVERIFY(problems(R"json([{"id": "A", "steps": []}, {"id": "A", "steps": []}])json").contains("编号都是「A」"));
    QVERIFY(problems(R"json([{"id": "A", "steps": [{"type": "call", "flow": "Nope"}]}])json").contains("「Nope」不存在"));

    // A → B → C → A 绕成环；if 分支里的调用也要查
    const QString cycle = problems(R"json([
        {"id": "A", "steps": [{"type": "call", "flow": "B"}]},
        {"id": "B", "steps": [{"type": "if", "condition": {"op": "exists"}, "then": [{"type": "call", "flow": "C"}]}]},
        {"id": "C", "steps": [{"type": "call", "flow": "A"}]}])json");
    QVERIFY2(cycle.contains("循环调用") && cycle.contains("A → B → C → A"), qPrintable(cycle));

    // 自己调自己
    QVERIFY(problems(R"json([{"id": "Self", "steps": [{"type": "call", "flow": "Self"}]}])json").contains("循环调用"));

    // 引用了指令台里没有的指令
    CommandStore commands;
    QVERIFY(problems(R"json([{"id": "A", "steps": [{"type": "send", "command": "gone"}]}])json", &commands)
                .contains("「gone」在指令台里不存在"));

    // 一条 18 层的调用链：超过 16 层
    QJsonArray chain;
    for (int i = 0; i < 18; ++i) {
        QJsonArray steps;
        if (i < 17)
            steps.append(QJsonObject{{"type", "call"}, {"flow", QString("F%1").arg(i + 1)}});
        chain.append(QJsonObject{{"id", QString("F%1").arg(i)}, {"steps", steps}});
    }
    QVERIFY(problems(QJsonDocument(chain).toJson().constData()).contains("超过 16 层"));
}

void TestAutomation::storeLoadAndSave()
{
    AutomationStore store;
    QSignalSpy changed(&store, &AutomationStore::changed);
    QStringList errors;
    QVERIFY2(store.load(AutomationStore::example(), nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.flows().size(), 2);
    QCOMPARE(store.rules().size(), 1);
    QVERIFY(store.findFlow("PingTest"));
    QCOMPARE(store.manualSend(), AutomationStore::ManualSend::Ask);
    QCOMPARE(changed.size(), 1);

    // 存出来再读回去，一样
    AutomationStore copy;
    QVERIFY(copy.load(store.toJson(), nullptr, nullptr));
    QCOMPARE(copy.toJson(), store.toJson());

    store.setManualSend(AutomationStore::ManualSend::Allow);
    QSignalSpy flowsChanged(&store, &AutomationStore::flowsChanged);
    QSignalSpy rulesChanged(&store, &AutomationStore::rulesChanged);
    store.setRuleEnabled("AfterFiveSeconds", true);
    QCOMPARE(rulesChanged.size(), 1);
    QCOMPARE(flowsChanged.size(), 0);  // 只是启用一条规则，流程没变，正在运行的流程不该被打断
    QCOMPARE(store.toJson().value("manualSend").toString(), QString("allow"));
    QVERIFY(store.rules().first().enabled);

    // 有错整个不换：规则要启动的流程不存在、规则编号重复、流程循环调用、manualSend 写错
    const QJsonObject bad = QJsonDocument::fromJson(R"json({"manualSend": "maybe",
        "flows": [{"id": "A", "steps": [{"type": "call", "flow": "A"}]}],
        "rules": [{"id": "r", "startFlow": "Nope", "condition": {"op": "exists"}},
                  {"id": "r", "startFlow": "A", "condition": {"op": "exists"}}]})json").object();
    QVERIFY(!store.load(bad, nullptr, &errors));
    const QString all = errors.join('\n');
    QVERIFY(all.contains("manualSend"));
    QVERIFY(all.contains("「Nope」不存在"));
    QVERIFY(all.contains("编号都是「r」"));
    QVERIFY(all.contains("循环调用"));
    QCOMPARE(store.flows().size(), 2);  // 还是原来的

    // 指令台里没有的指令只提醒，不挡着
    CommandStore commands;
    QStringList warnings;
    QVERIFY(store.load(QJsonDocument::fromJson(R"json({"flows": [{"id": "A", "steps": [{"type": "send", "command": "gone"}]}]})json").object(),
                       &commands, &errors, &warnings));
    QCOMPARE(warnings.size(), 1);
    QVERIFY(warnings.first().contains("「gone」"));
}

// 文件里的配置读不懂(手改坏了，或者以后的新版本写的)：不能因为这次读不懂就把它清空
void TestAutomation::storeKeepsUnreadableConfig()
{
    const QJsonObject future = QJsonDocument::fromJson(R"json({"manualSend": "allow",
        "flows": [{"id": "A", "steps": [{"type": "teleport"}]}]})json").object();
    AutomationStore store;
    const QStringList errors = store.restore(future, nullptr);
    QVERIFY(!errors.isEmpty());
    QVERIFY(store.flows().isEmpty());
    QCOMPARE(store.manualSend(), AutomationStore::ManualSend::Allow);
    QCOMPARE(store.toJson(), future);  // 保存时原样写回去
    QVERIFY(store.hasUnparsed());

    // 之后读进一份好的，就换成好的
    QVERIFY(store.load(AutomationStore::example(), nullptr, nullptr));
    QCOMPARE(store.flows().size(), 2);
    QVERIFY(store.toJson() != future);
    QVERIFY(!store.hasUnparsed());

    QVERIFY(store.restore(QJsonObject(), nullptr).isEmpty());  // 老文件没有 automation：空配置
    QVERIFY(store.flows().isEmpty());
}

// 示例流程按「测试数据」的回显方式(收到命令：xxx)跑一遍，规则也能触发
void TestAutomation::storeExampleRunsWithTestData()
{
    AutomationStore store;
    QVERIFY(store.load(AutomationStore::example(), nullptr, nullptr));

    FlowRunner runner;
    runner.setFlows(store.flows());
    FakeDevice device(runner);
    device.replies.insert("PING\r\n", {"收到命令：PING"});
    device.replies.insert("VERSION\r\n", {"收到命令：VERSION"});

    QStringList log;
    QCOMPARE(runFlow(runner, "Main", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("设备有回应"));
    QVERIFY(log.contains("版本号对得上"));
    QVERIFY(log.contains("全部完成"));

    store.setRuleEnabled("AfterFiveSeconds", true);
    RuleEngine rules;
    rules.setRules(store.rules());
    QCOMPARE(feed(rules, {"测试数据：已运行 4 秒", "测试数据：已运行 5 秒", "测试数据：已运行 6 秒"}),
             (QList<int>{0, 1, 1}));
}


// 流程编辑界面的步骤卡片靠它显示每一步是什么，说法要看得懂
// 规则卡片上的人话描述：简单正则翻成「已运行 N 秒」，翻不了的照原样
void TestAutomation::describeCheckPlainReadable()
{
    Extract e;
    e.mode = Extract::Mode::Regex;
    e.pattern = QStringLiteral("已运行 (\\d+) 秒");
    Condition c;
    c.op = Condition::Op::GreaterEqual;
    c.expected = QStringLiteral("5");
    QCOMPARE(describeCheckPlain(e, c), QStringLiteral("「已运行 N 秒」里的 N ≥ 5"));

    e.pattern = QStringLiteral("^CRC:\\s*(0x[0-9A-F]+)$");
    c.op = Condition::Op::Equal;
    c.expected = QStringLiteral("0x1234");
    QCOMPARE(describeCheckPlain(e, c), QStringLiteral("「CRC: N」里的 N = 「0x1234」"));

    e.pattern = QStringLiteral("READY\\.");
    c.op = Condition::Op::Exists;
    QCOMPARE(describeCheckPlain(e, c), QStringLiteral("收到「READY.」"));

    e.pattern = QStringLiteral("(OK|FAIL)\\d");  // 括号外还有 \d：翻不了，照原样
    c.op = Condition::Op::Equal;
    c.expected = QStringLiteral("${R}");
    QCOMPARE(describeCheckPlain(e, c), QStringLiteral("正则 (OK|FAIL)\\d = ${R}"));

    Extract whole;
    c.op = Condition::Op::Contains;
    c.expected = QStringLiteral("OK");
    QCOMPARE(describeCheckPlain(whole, c), QStringLiteral("整行 包含 「OK」"));

    // 判断变量：主语是变量，不写「整行」；运行日志带上现在的值
    c.op = Condition::Op::NotEqual;
    c.expected = QStringLiteral("7583");
    QCOMPARE(describeVariableCheck("FLASH_CRC", whole, c), QStringLiteral("变量 FLASH_CRC != \"7583\""));
    QCOMPARE(describeVariableCheck("FLASH_CRC", whole, c, "1111"), QStringLiteral("变量 FLASH_CRC(1111) != \"7583\""));
    Extract part;
    part.mode = Extract::Mode::Split;
    part.delimiter = QStringLiteral(",");
    part.index = 1;
    QCOMPARE(describeVariableCheck("V", part, c), QStringLiteral("变量 V：按「,」切开第 1 段 != \"7583\""));
}

// 日志步骤可以选颜色(level)：读写往返、写错报错；运行时颜色跟着日志传出去，流程成功 / 失败那一行自动标绿 / 红
// 正在跑的流程编号：调用子流程时也是最外层那个；没在运行是空的(界面按它找卡片发光，名字可能重复)
void TestAutomation::currentFlowIdIsOuterFlow()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"([
        {"id": "Outer", "name": "同名", "steps": [{"type": "call", "flow": "Inner"}]},
        {"id": "Inner", "name": "同名", "steps": [{"type": "delay", "ms": 20}]}])"));
    QCOMPARE(runner.currentFlowId(), QString());
    QStringList seen;
    QObject::connect(&runner, &FlowRunner::stepChanged, &runner, [&] { seen.append(runner.currentFlowId()); });
    QCOMPARE(runFlow(runner, "Outer"), FlowRunner::Result::Success);
    QVERIFY(!seen.isEmpty());
    for (const QString &id : std::as_const(seen))
        QCOMPARE(id, QStringLiteral("Outer"));
    QCOMPARE(runner.currentFlowId(), QString());
}

void TestAutomation::logLevelColors()
{
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonObject{{"type", "log"}, {"message", "Flash CRC 正确"}, {"level", "success"}}, step, QString(), &error));
    QCOMPARE(step.level, QStringLiteral("success"));
    QCOMPARE(step.toJson().value("level").toString(), QStringLiteral("success"));
    QVERIFY(Step::fromJson(QJsonObject{{"type", "log"}, {"message", "x"}}, step, QString(), &error));
    QVERIFY(!step.toJson().contains("level"));  // 默认颜色不写
    QVERIFY(Step::fromJson(QJsonObject{{"type", "log"}, {"message", "x"}, {"level", "purple"}}, step, QString(), &error));
    QVERIFY(Step::fromJson(QJsonObject{{"type", "log"}, {"message", "x"}, {"level", "#FF66cc"}}, step, QString(), &error));  // 自定义
    QCOMPARE(step.toJson().value("level").toString(), QStringLiteral("#FF66cc"));
    for (const char *bad : {"rainbow", "#12345", "#ggg000", "red"}) {
        QVERIFY2(!Step::fromJson(QJsonObject{{"type", "log"}, {"message", "x"}, {"level", bad}}, step, QString(), &error), bad);
        QVERIFY(error.contains("level"));
    }

    FlowRunner runner;
    runner.setFlows(makeFlows(R"([{"id": "A", "steps": [
        {"type": "log", "message": "好", "level": "success"},
        {"type": "log", "message": "坏", "level": "error"},
        {"type": "log", "message": "普通"}]}])"));
    QSignalSpy logs(&runner, &FlowRunner::logMessage);
    QCOMPARE(runFlow(runner, "A"), FlowRunner::Result::Success);
    QHash<QString, QString> levels;
    for (const QList<QVariant> &args : logs)
        levels.insert(args.at(0).toString(), args.at(1).toString());
    QCOMPARE(levels.value("好"), QStringLiteral("success"));
    QCOMPARE(levels.value("坏"), QStringLiteral("error"));
    QCOMPARE(levels.value("普通"), QString());
    bool finishedGreen = false;
    for (auto it = levels.cbegin(); it != levels.cend(); ++it)
        finishedGreen = finishedGreen || (it.key().startsWith("流程") && it.value() == QLatin1String("success"));
    QVERIFY(finishedGreen);
}

void TestAutomation::describeSteps()
{
    const QList<Flow> flows = makeFlows(R"([{"id": "A", "steps": [
        {"type": "send", "data": "f", "lineEnding": ""},
        {"type": "send", "data": "STOP"},
        {"type": "send", "data": "AA 55", "format": "hex"},
        {"type": "send", "command": "gone"},
        {"type": "wait", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
         "condition": {"op": "!=", "expected": "0x1234"}, "timeoutMs": 500, "retries": 2, "resend": true},
        {"type": "wait", "match": "OK", "onTimeout": "continue"},
        {"type": "delay", "ms": 200},
        {"type": "return", "result": "fail", "message": "CRC 不对"},
        {"type": "call", "flow": "A", "onFail": "continue"}]}])");
    const std::vector<Step> &steps = flows.first().steps;
    QCOMPARE(describeStep(steps[0], nullptr), QString("f"));
    QCOMPARE(describeStep(steps[1], nullptr), QString("STOP  \\r\\n"));
    QCOMPARE(describeStep(steps[2], nullptr), QString("HEX AA 55"));
    QCOMPARE(describeStep(steps[3], nullptr), QString("指令「gone」(指令台里没有)"));
    QCOMPARE(describeStep(steps[4], nullptr), QString("INV Flash CRC != \"0x1234\" · 500 ms · 重发重试 2 次"));
    QCOMPARE(describeStep(steps[5], nullptr), QString("整行 包含 \"OK\" · 1000 ms · 超时也继续"));
    QCOMPARE(describeStep(steps[6], nullptr), QString("200 ms"));
    QCOMPARE(describeStep(steps[7], nullptr), QString("失败：CRC 不对"));
    QCOMPARE(describeStep(steps[8], nullptr), QString("「A」· 失败也继续"));
    QList<Flow> named = flows;
    named.first().name = "升级";
    QCOMPARE(describeStep(steps[8], nullptr, &named), QString("「升级」· 失败也继续"));  // 有流程表就显示名字
    QCOMPARE(stepTypeTitle(Step::Type::If), QString("条件判断"));

    // 指令台里有这条指令：显示指令名
    CommandStore commands;
    Command stop;
    stop.name = "停止";
    stop.content = "STOP";
    commands.add(stop);
    Step send;
    send.type = Step::Type::Send;
    send.command = commands.at(0).id;
    QCOMPARE(describeStep(send, &commands), QString("指令「停止」"));
}

// 「传输文件」：执行引擎发 transferRequested 后停下来等，主窗口传完调 transferFinished 才往下走
void TestAutomation::transferStep()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"([{"id": "Up", "name": "升级", "steps": [
        {"type": "send", "data": "f", "lineEnding": ""},
        {"type": "transfer", "file": "固件"},
        {"type": "transfer", "file": "配置", "transfer": {"protocol": "raw", "chunkSize": 64, "intervalMs": 5}},
        {"type": "log", "message": "都传完了"}]}])"));

    QList<QList<QVariant>> requests;
    QObject context;
    QObject::connect(&runner, &FlowRunner::transferRequested, &context,
                     [&](const QString &file, bool own, const QJsonObject &options) {
                         requests.append({file, own, options});
                         // 过一会儿"传完"：模拟真的在传
                         QTimer::singleShot(10, &context, [&runner] { runner.transferFinished(true, "传完"); });
                     });
    QStringList log;
    QCOMPARE(runFlow(runner, "Up", &log), FlowRunner::Result::Success);
    QCOMPARE(requests.size(), 2);
    QCOMPARE(requests[0][0].toString(), QString("固件"));
    QCOMPARE(requests[0][1].toBool(), false);  // 用文件区里设好的传输方式
    QCOMPARE(requests[1][1].toBool(), true);
    QCOMPARE(requests[1][2].toJsonObject().value("protocol").toString(), QString("raw"));
    QVERIFY(log.contains("都传完了"));

    // 存出来再读回去，传输设置还在
    const QJsonObject json = makeFlows(R"([{"id": "A", "steps": [
        {"type": "transfer", "file": "x", "transfer": {"protocol": "xmodem1k"}, "onFail": "continue"}]}])").first().toJson();
    Flow copy;
    QVERIFY(Flow::fromJson(json, copy, nullptr));
    QCOMPARE(copy.steps[0].transferOptions.protocol, TransferOptions::Protocol::Xmodem1K);
    QVERIFY(copy.steps[0].continueOnFail);
    QCOMPARE(describeStep(copy.steps[0], nullptr), QString("「x」 · XMODEM-1K · 失败也继续"));

    // 写错了：没写文件、传输方式不认识
    QString error;
    QVERIFY(!Flow::fromJson(QJsonDocument::fromJson(R"({"id": "B", "steps": [{"type": "transfer"}]})").object(), copy, &error));
    QVERIFY(error.contains("file"));
    QVERIFY(!Flow::fromJson(QJsonDocument::fromJson(
        R"({"id": "B", "steps": [{"type": "transfer", "file": "x", "transfer": {"protocol": "zmodem"}}]})").object(), copy, &error));
    QVERIFY(error.contains("zmodem"));
}

void TestAutomation::transferStepFailsOrStops()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"([
        {"id": "Fail", "steps": [{"type": "transfer", "file": "固件"}, {"type": "log", "message": "不该走到这"}]},
        {"id": "Go", "steps": [{"type": "transfer", "file": "固件", "onFail": "continue"}, {"type": "log", "message": "接着走"}]},
        {"id": "Hang", "steps": [{"type": "transfer", "file": "固件"}]}])"));

    // 当场失败(比如没连接、文件不在了)：主窗口在信号里就调 transferFinished(false)
    bool failNow = true;
    QObject context;
    QObject::connect(&runner, &FlowRunner::transferRequested, &context, [&] {
        if (failNow)
            runner.transferFinished(false, "文件不在了");
    });
    QStringList log;
    QCOMPARE(runFlow(runner, "Fail", &log), FlowRunner::Result::Failed);
    QVERIFY(!log.contains("不该走到这"));
    QVERIFY(log.join('\n').contains("文件不在了"));

    log.clear();
    QCOMPARE(runFlow(runner, "Go", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走"));

    // 传到一半手动停止：按取消结束，之后再报结果也不起作用
    failNow = false;
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Hang"));
    QVERIFY(runner.isRunning());
    runner.stop();
    QCOMPARE(finished.last().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);
    runner.transferFinished(true, "迟到的结果");
    QVERIFY(!runner.isRunning());
}

// 规则的"触发后延时"：板子菜单还没打完就发命令会被吃掉，等一会儿再开始
void TestAutomation::startWithDelay()
{
    // 配置读写
    const Rule rule = makeRule(R"({"id": "r", "startFlow": "Up", "trigger": {"mode": "once", "delayMs": 300},
        "extract": {"mode": "whole_line"}, "condition": {"op": "contains", "expected": "Inverter Driver"}})");
    QCOMPARE(rule.delayMs, 300);
    Rule copy;
    QVERIFY(Rule::fromJson(rule.toJson(), copy, nullptr));
    QCOMPARE(copy.delayMs, 300);
    QVERIFY(copy.once);
    QString error;
    QVERIFY(!Rule::fromJson(QJsonDocument::fromJson(R"({"id": "r", "startFlow": "Up", "trigger": {"delayMs": -1},
        "condition": {"op": "exists"}})").object(), copy, &error));
    QVERIFY(error.contains("delayMs"));

    // 延时期间已经算运行中；收到的行不当成回复；到点才执行第一步
    FlowRunner runner;
    runner.setFlows(makeFlows(R"([{"id": "Up", "name": "升级", "steps": [
        {"type": "send", "data": "f", "lineEnding": ""},
        {"type": "wait", "match": "OK", "timeoutMs": 500}]}])"));
    FakeDevice device(runner);
    device.replies.insert("f", {"OK"});
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QElapsedTimer clock;
    clock.start();
    QVERIFY(runner.start("Up", 100));
    QVERIFY(runner.isRunning());
    QVERIFY(device.received.isEmpty());  // 还没发
    runner.feedLine("OK");                // 延时期间来的，不算
    QVERIFY(finished.wait(2000));
    QCOMPARE(finished.first().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);
    QVERIFY(clock.elapsed() >= 100);
    QCOMPARE(device.received, (QList<QByteArray>{"f"}));

    // 延时期间停止：按取消结束，什么都没发
    device.received.clear();
    finished.clear();
    QVERIFY(runner.start("Up", 1000));
    runner.stop();
    QCOMPARE(finished.first().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);
    QTest::qWait(50);
    QVERIFY(device.received.isEmpty());
}

// 方案：新建、切换(各自的流程互不影响，文件区共用)、改名、删除，存进布局再读回来
void TestAutomation::profilesSwitchAndSave()
{
    CommandStore commands;
    AutomationStore automation;
    FileStore files;
    ProfileStore profiles(&automation, &files, &commands);
    QCOMPARE(profiles.count(), 1);
    QCOMPARE(profiles.currentName(), QString("默认"));

    // 老布局：只有 "automation" 和 "files"，读成「默认」方案
    const QJsonObject example = AutomationStore::example();
    const QJsonArray oneFile{QJsonObject{{"id", "f1"}, {"name", "固件"}, {"path", "/tmp/fw.bin"}}};
    QVERIFY(profiles.restore({{"automation", example}, {"files", oneFile}}).isEmpty());
    QCOMPARE(profiles.count(), 1);
    QCOMPARE(profiles.currentName(), QString("默认"));
    const int exampleFlows = int(automation.flows().size());
    QVERIFY(exampleFlows > 0);
    QCOMPARE(files.count(), 1);

    // 新建：名字不能空、不能重名
    QString error;
    QCOMPARE(profiles.create("  ", &error), -1);
    QVERIFY(!error.isEmpty());
    QCOMPARE(profiles.create("默认", &error), -1);
    const int aging = profiles.create(" 老化测试 ", &error);
    QCOMPARE(aging, 1);
    QCOMPARE(profiles.at(aging).name, QString("老化测试"));  // 去掉两边的空格
    QCOMPARE(profiles.currentIndex(), 0);  // 新建不切换

    // 切到新方案：流程是空的，文件区还是这台电脑的那份
    QSignalSpy rulesChanged(&automation, &AutomationStore::rulesChanged);
    QVERIFY(profiles.switchTo(aging).isEmpty());
    QCOMPARE(profiles.currentName(), QString("老化测试"));
    QCOMPARE(automation.flows().size(), 0);
    QCOMPARE(automation.rules().size(), 0);
    QCOMPARE(files.count(), 1);
    QVERIFY(rulesChanged.count() > 0);  // 规则引擎会跟着换

    // 在新方案里加一个流程、一个文件，切回去再切回来：流程各是各的，文件两边都看得到
    const QJsonObject oneFlow = QJsonDocument::fromJson(R"({"flows": [{"id": "Aging", "name": "老化",
        "steps": [{"type": "log", "message": "开始"}]}]})").object();
    QVERIFY(automation.load(oneFlow, &commands, nullptr));
    FileEntry entry;
    entry.name = "老化脚本";
    entry.path = "/tmp/aging.bin";
    files.add(entry);
    QVERIFY(profiles.switchTo(0).isEmpty());
    QCOMPARE(int(automation.flows().size()), exampleFlows);
    QCOMPARE(files.count(), 2);
    QVERIFY(profiles.switchTo(aging).isEmpty());
    QCOMPARE(automation.flows().size(), 1);
    QCOMPARE(automation.flows().first().id, QString("Aging"));
    QCOMPARE(files.at(1).name, QString("老化脚本"));

    // 改名：不能跟别的重名，跟自己一样可以
    QVERIFY(!profiles.rename(aging, "默认", &error));
    QVERIFY(profiles.rename(aging, "老化测试", &error));
    QVERIFY(profiles.rename(aging, "老化", &error));

    // 存进布局再读进另一套存储：方案、当前是哪个、内容都一样
    QJsonObject layout;
    profiles.save(&layout);
    QCOMPARE(layout.value("automation").toObject().value("flows").toArray().size(), 1);  // 旧版本程序也能读到当前方案
    QCOMPARE(layout.value("files").toArray().size(), 2);  // 文件区只存一份
    for (const QJsonValue &item : layout.value("profiles").toObject().value("list").toArray())
        QVERIFY(!item.toObject().contains("files"));
    AutomationStore automation2;
    FileStore files2;
    ProfileStore profiles2(&automation2, &files2, &commands);
    QVERIFY(profiles2.restore(layout).isEmpty());
    QCOMPARE(profiles2.count(), 2);
    QCOMPARE(profiles2.currentName(), QString("老化"));
    QCOMPARE(automation2.flows().first().id, QString("Aging"));
    QVERIFY(profiles2.switchTo(0).isEmpty());
    QCOMPARE(int(automation2.flows().size()), exampleFlows);
    QCOMPARE(files2.count(), 2);
    QCOMPARE(files2.at(0).path, QString("/tmp/fw.bin"));

    // 以前的布局：每个方案各有一份文件区，读进来合成一份(当前方案的在前面，标签冲突时留它的)
    const QJsonObject oldLayout = QJsonDocument::fromJson(R"json({"profiles": {"current": "p2", "list": [
        {"id": "p1", "name": "调试", "automation": {}, "files": [{"id": "a", "name": "A", "path": "/a.bin", "tags": ["7583"]}]},
        {"id": "p2", "name": "量产", "automation": {}, "files": [{"id": "b", "name": "B", "path": "/b.bin", "tags": ["7583"]}]}]},
        "files": [{"id": "b", "name": "B", "path": "/b.bin", "tags": ["7583"]}]})json").object();
    AutomationStore automation3;
    FileStore files3;
    ProfileStore profiles3(&automation3, &files3, &commands);
    QVERIFY(profiles3.restore(oldLayout).isEmpty());
    QCOMPARE(files3.count(), 2);
    QCOMPARE(files3.at(files3.find("7583")).id, QString("b"));
    QVERIFY(files3.at(files3.indexOf("a")).tags.isEmpty());
    // 只给方案、不给文件区(导入配置时只合流程)：文件区不动
    QJsonObject onlyProfiles = oldLayout.value("profiles").toObject();
    QJsonArray withoutFiles;
    for (const QJsonValue &item : onlyProfiles.value("list").toArray()) {
        QJsonObject profile = item.toObject();
        profile.remove("files");
        withoutFiles.append(profile);
    }
    onlyProfiles.insert("list", withoutFiles);
    QVERIFY(profiles3.restore(QJsonObject{{"profiles", onlyProfiles}}).isEmpty());
    QCOMPARE(files3.count(), 2);

    // 删除：删当前的会换到旁边那个；最后一个删不了
    QVERIFY(profiles2.remove(0, &error));
    QCOMPARE(profiles2.count(), 1);
    QCOMPARE(profiles2.currentName(), QString("老化"));
    QCOMPARE(automation2.flows().first().id, QString("Aging"));
    QVERIFY(!profiles2.remove(0, &error));
    QVERIFY(!error.isEmpty());

    // 删前面的：当前方案的位置跟着往前挪
    QCOMPARE(profiles2.create("调试", &error), 1);
    QVERIFY(profiles2.switchTo(1).isEmpty());
    QVERIFY(profiles2.remove(0, &error));
    QCOMPARE(profiles2.currentIndex(), 0);
    QCOMPARE(profiles2.currentName(), QString("调试"));
}

// 导出一个方案再导入；也能直接导入「编辑 JSON」那种只有流程和规则的配置
void TestAutomation::profilesImportExport()
{
    CommandStore commands;
    AutomationStore automation;
    FileStore files;
    ProfileStore profiles(&automation, &files, &commands);
    QVERIFY(automation.load(AutomationStore::example(), &commands, nullptr));
    FileEntry entry;
    entry.name = "固件";
    entry.path = "/tmp/fw.bin";
    files.add(entry);

    const QJsonObject exported = profiles.exportProfile(0);
    QCOMPARE(exported.value("velixProfile").toInt(), ProfileStore::kFormatVersion);
    QCOMPARE(exported.value("name").toString(), QString("默认"));
    QVERIFY(!exported.contains("files"));  // 文件区是这台电脑的，不跟方案走

    // 导入：重名就加 (2)，不切换过去
    QStringList errors;
    const int copy = profiles.importProfile(exported, "随便", &errors);
    QCOMPARE(copy, 1);
    QVERIFY(errors.isEmpty());
    QCOMPARE(profiles.at(copy).name, QString("默认 (2)"));
    QCOMPARE(profiles.currentIndex(), 0);
    QVERIFY(profiles.switchTo(copy).isEmpty());
    QCOMPARE(automation.flows().size(), AutomationStore::example().value("flows").toArray().size());
    QCOMPARE(files.count(), 1);

    // 以前导出的方案带着文件区：不看，这台电脑的文件区不动
    QJsonObject oldExport = exported;
    oldExport.insert("files", QJsonArray{QJsonObject{{"id", "x"}, {"name", "别人的"}, {"path", "D:/fw.bin"}}});
    QVERIFY(profiles.importProfile(oldExport, "旧", &errors) >= 0);
    QCOMPARE(files.count(), 1);

    // 只有流程和规则的配置(比如 boot5.json)：用文件名当名字
    const int bare = profiles.importProfile(AutomationStore::example(), "boot5", &errors);
    QCOMPARE(profiles.at(bare).name, QString("boot5"));

    // 流程写错了：不导入，原因写清楚
    const int count = profiles.count();
    const QJsonObject broken = QJsonDocument::fromJson(R"({"flows": [{"id": "A", "steps": [{"type": "飞"}]}]})").object();
    QCOMPARE(profiles.importProfile(broken, "坏的", &errors), -1);
    QVERIFY(!errors.isEmpty());
    QCOMPARE(profiles.count(), count);

    // 不认识的文件、新版本导出的文件：不导入
    errors.clear();
    QCOMPARE(profiles.importProfile(QJsonObject{{"hello", 1}}, "x", &errors), -1);
    QVERIFY(!errors.isEmpty());
    errors.clear();
    QCOMPARE(profiles.importProfile(QJsonObject{{"velixProfile", 99}}, "x", &errors), -1);
    QVERIFY(!errors.isEmpty());
}

void TestAutomation::profilesMigrateWaitTimeout()
{
    auto findStepTimeout = [](const std::vector<Step> &steps, const QString &stepId, auto &self) -> int {
        for (const Step &step : steps) {
            if (step.type == Step::Type::Wait && step.id == stepId)
                return step.timeoutMs;
            for (const std::vector<Step> *branch : {&step.thenSteps, &step.elseSteps, &step.repeatSteps}) {
                const int found = self(*branch, stepId, self);
                if (found >= 0)
                    return found;
            }
        }
        return -1;
    };

    // 构造旧版 airchico 方案(「等下一次菜单」原为 10000 ms)，用户改过变量值
    const auto makeOldProfile = [](int nextMenuTimeoutMs, const QString &flashTarget) {
        const QString json = QString::fromUtf8(R"json({
            "velixProfile": 1,
            "name": "airchico",
            "automation": {
                "variables": {"FLASH_TARGET": "%1", "EEPROM_TARGET": "D4E5"},
                "flows": [{
                    "id": "BootCheck",
                    "name": "固件更新",
                    "steps": [
                        {"type": "wait", "id": "烧完 Flash 后的菜单(不响应)",
                         "condition": {"op": "contains", "expected": "EEPROM Upgrade"},
                         "extract": {"mode": "whole_line"}, "timeoutMs": 10000, "onTimeout": "continue"},
                        {"type": "if", "variable": "EEPROM_CRC",
                         "condition": {"op": "!=", "expected": "${EEPROM_TARGET}"},
                         "extract": {"mode": "whole_line"},
                         "then": [{
                             "type": "if", "variable": "NEED_MENU",
                             "condition": {"op": "==", "expected": "1"},
                             "extract": {"mode": "whole_line"},
                             "then": [{
                                 "type": "wait", "id": "等下一次菜单",
                                 "condition": {"op": "contains", "expected": "EEPROM Upgrade"},
                                 "extract": {"mode": "whole_line"}, "timeoutMs": %2
                             }]
                         }]}
                    ]
                }]
            }
        })json").arg(flashTarget).arg(nextMenuTimeoutMs);
        return QJsonDocument::fromJson(json.toUtf8()).object();
    };

    CommandStore commands;
    AutomationStore automation;
    FileStore files;
    ProfileStore profiles(&automation, &files, &commands);
    QStringList errors;
    // 方案 1(当前激活)：旧版 10000 ms，自定义了 FLASH_TARGET
    const int activeIdx = profiles.importProfile(makeOldProfile(10000, "BEEF"), "airchico", &errors);
    QVERIFY2(activeIdx >= 0, qPrintable(errors.join("; ")));
    // 方案 2(非激活)：旧版 10000 ms
    const int inactiveIdx = profiles.importProfile(makeOldProfile(10000, "CAFE"), "airchico-backup", &errors);
    QVERIFY2(inactiveIdx >= 0, qPrintable(errors.join("; ")));
    // 方案 3(非激活)：用户已手动改成 15000 ms，不应被覆盖
    const int customIdx = profiles.importProfile(makeOldProfile(15000, "DEAD"), "airchico-custom", &errors);
    QVERIFY2(customIdx >= 0, qPrintable(errors.join("; ")));

    QVERIFY(profiles.switchTo(activeIdx).isEmpty());
    QCOMPARE(profiles.migrateWaitTimeout("BootCheck", "等下一次菜单", "EEPROM Upgrade", 10000, 20000), 2);

    // 当前方案已立即更新到 20000 ms，且保留用户变量与其它步骤超时
    const Flow *bootCheck = automation.findFlow("BootCheck");
    QVERIFY(bootCheck != nullptr);
    QCOMPARE(findStepTimeout(bootCheck->steps, "等下一次菜单", findStepTimeout), 20000);
    QCOMPARE(findStepTimeout(bootCheck->steps, "烧完 Flash 后的菜单(不响应)", findStepTimeout), 10000);
    QCOMPARE(automation.variables().value("FLASH_TARGET"), QString("BEEF"));

    // 切到非激活的旧版方案：也已更新到 20000 ms
    QVERIFY(profiles.switchTo(inactiveIdx).isEmpty());
    bootCheck = automation.findFlow("BootCheck");
    QVERIFY(bootCheck != nullptr);
    QCOMPARE(findStepTimeout(bootCheck->steps, "等下一次菜单", findStepTimeout), 20000);
    QCOMPARE(automation.variables().value("FLASH_TARGET"), QString("CAFE"));

    // 切到用户手动改过的方案：保持 15000 ms 不变
    QVERIFY(profiles.switchTo(customIdx).isEmpty());
    bootCheck = automation.findFlow("BootCheck");
    QVERIFY(bootCheck != nullptr);
    QCOMPARE(findStepTimeout(bootCheck->steps, "等下一次菜单", findStepTimeout), 15000);

    // 再次调用不再重复改动
    QCOMPARE(profiles.migrateWaitTimeout("BootCheck", "等下一次菜单", "EEPROM Upgrade", 10000, 20000), 0);
}

// 格式说明里标了 velix 的完整例子都要能读进来(中文版 automation-json-reference.md、给 AI 的 automation-ai-spec.md)：
// 改了格式忘了改文档，这里会报错
void TestAutomation::referenceExamplesLoad()
{
    // {文件名, 至少几个例子}
    const QList<QPair<QString, int>> docs = {{QStringLiteral("automation-json-reference.md"), 3},
                                            {QStringLiteral("automation-ai-spec.md"), 1}};
    for (const auto &[name, minimum] : docs) {
        QFile file(QStringLiteral(VELIX_DOCS_DIR "/") + name);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(name));
        // Windows 上 git 取代码时会把换行改成 \r\n，统一回 \n 再找例子(不然一个都找不到)
        QString text = QString::fromUtf8(file.readAll());
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

        int examples = 0;
        qsizetype at = 0;
        const QString open = QStringLiteral("```json velix\n");
        while ((at = text.indexOf(open, at)) >= 0) {
            const qsizetype start = at + open.size();
            const qsizetype end = text.indexOf(QStringLiteral("\n```"), start);
            QVERIFY(end > start);
            QJsonParseError parseError;
            const QJsonDocument document = QJsonDocument::fromJson(text.mid(start, end - start).toUtf8(), &parseError);
            QVERIFY2(parseError.error == QJsonParseError::NoError,
                     qPrintable(QStringLiteral("%1 第 %2 个例子 JSON 写错了：%3").arg(name).arg(examples + 1).arg(parseError.errorString())));
            CommandStore commands;
            AutomationStore store;
            QStringList errors;
            QVERIFY2(store.load(document.object(), &commands, &errors),
                     qPrintable(QStringLiteral("%1 第 %2 个例子读不进来：%3").arg(name).arg(examples + 1).arg(errors.join(QLatin1Char(' ')))));
            ++examples;
            at = end;
        }
        QVERIFY2(examples >= minimum, qPrintable(name));
    }
}


void TestAutomation::variablesExpand()
{
    const Variables vars{{"FLASH_TARGET", "0x1234"}, {"N", "3"}};
    QStringList missing;
    QCOMPARE(expandVariables(QString("CRC=${FLASH_TARGET}"), vars, &missing), QString("CRC=0x1234"));
    QCOMPARE(expandVariables(QString("${N}-${ N }-${N}"), vars, &missing), QString("3-3-3"));  // 名字两边的空格不算
    QCOMPARE(expandVariables(QString("没有变量 $N {N}"), vars, &missing), QString("没有变量 $N {N}"));
    QVERIFY(missing.isEmpty());
    QCOMPARE(expandVariables(QString("${NOPE}/${NOPE}"), vars, &missing), QString("${NOPE}/${NOPE}"));  // 没定义的原样留着
    QCOMPARE(missing, QStringList{"NOPE"});  // 只记一次

    // JSON：所有字符串值都换，键名、数字不换
    const QJsonObject json = QJsonDocument::fromJson(
        R"({"${N}": "${N}", "list": ["${FLASH_TARGET}", 5], "inner": {"file": "${FLASH_TARGET}"}})").object();
    const QJsonObject expanded = expandVariables(json, vars, nullptr).toObject();
    QCOMPARE(expanded.value("${N}").toString(), QString("3"));
    QCOMPARE(expanded.value("list").toArray().at(0).toString(), QString("0x1234"));
    QCOMPARE(expanded.value("list").toArray().at(1).toInt(), 5);
    QCOMPARE(expanded.value("inner").toObject().value("file").toString(), QString("0x1234"));

    QCOMPARE(wholeVariable(" ${ FLASH_TARGET } "), QString("FLASH_TARGET"));
    QVERIFY(wholeVariable("SET ${N}").isEmpty());   // 跟别的字拼在一起：不算
    QVERIFY(wholeVariable("${A}${B}").isEmpty());
    QVERIFY(wholeVariable("0x1234").isEmpty());

    QVERIFY(isValidVariableName("FLASH_TARGET"));
    QVERIFY(isValidVariableName("_a1"));
    QVERIFY(!isValidVariableName("1A"));
    QVERIFY(!isValidVariableName("A-B"));
    QVERIFY(!isValidVariableName(""));

    // 有变量的目标值，读配置时先不查是不是数字
    Condition condition;
    QVERIFY(Condition::fromJson(QJsonDocument::fromJson(R"({"op": "==", "compare": "number", "expected": "${X}"})").object(),
                                condition, nullptr));
    QString error;
    QVERIFY(!Condition::fromJson(QJsonDocument::fromJson(R"({"op": "==", "compare": "number", "expected": "X"})").object(),
                                 condition, &error));
}

// 十六进制发送里的 ${变量:类型}：按变量的值编成字节，不带类型的照旧按文字换
void TestAutomation::hexVariables()
{
    // 读配置时：带类型的留到发送时换，只记下用到了哪个变量
    QStringList missing;
    QCOMPARE(expandVariables(QString("AA ${N:u8} ${N}"), Variables{{"N", "3"}}, &missing), QString("AA ${N:u8} 3"));
    QVERIFY(missing.isEmpty());
    QCOMPARE(expandVariables(QString("AA ${speed:i16le*10}"), Variables{}, &missing), QString("AA ${speed:i16le*10}"));
    QCOMPARE(missing, QStringList{"speed"});

    QString content = QStringLiteral("${a:u8} ${b:u16be} ${c:u8}");
    QString error;
    QVERIFY(fillHexVariables(&content, Variables{{"a", "0x1F"}, {"b", " 300 "}}, &error));  // 0x 开头也认，c 没有值原样留着
    QCOMPARE(content.simplified(), QString("1F 01 2C ${c:u8}"));
    content = QStringLiteral("${a:u8}");
    QVERIFY(!fillHexVariables(&content, Variables{{"a", "abc"}}, &error));
    QVERIFY(error.contains("不是数字"));

    // 读配置时查类型写法；不带类型的 ${addr}(变量里存着 "08 00" 这种)照旧能用
    Flow flow;
    QVERIFY(!Flow::fromJson(QJsonDocument::fromJson(
        R"({"id": "A", "steps": [{"type": "send", "data": "AA ${x:int16}", "format": "hex"}]})").object(), flow, &error));
    QVERIFY(error.contains("int16"));
    QVERIFY(Flow::fromJson(QJsonDocument::fromJson(
        R"({"id": "A", "steps": [{"type": "send", "data": "AA ${addr}", "format": "hex"}]})").object(), flow, &error));

    FlowRunner runner;
    runner.setVariables(Variables{{"speed", "150.3"}, {"addr", "08 00"}, {"bad", "快"}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Send", "steps": [
            {"type": "send", "data": "AA ${addr} ${speed:i16le*10}", "format": "hex"},
            {"type": "set", "name": "speed", "value": "-1"},
            {"type": "send", "data": "BB ${speed:i16be}", "format": "hex"}]},
        {"id": "Bad", "steps": [{"type": "send", "data": "AA ${bad:u8}", "format": "hex"}]}])json"));
    FakeDevice device(runner);
    QStringList log;
    QCOMPARE(runFlow(runner, "Send", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received, (QList<QByteArray>{QByteArray("\xAA\x08\x00\xDF\x05", 5), QByteArray("\xBB\xFF\xFF", 3)}));
    QVERIFY(log.contains("发送：AA 08 00 DF 05"));
    QCOMPARE(runFlow(runner, "Bad", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('\n').contains("不是数字"));
}

// 按字节等的写法：十六进制、??、| 隔开的几种、${变量:类型}
void TestAutomation::bytePattern()
{
    BytePattern pattern;
    QString error;
    QVERIFY(BytePattern::parse("AA 55 ?? 00", &pattern, &error));
    QCOMPARE(pattern.maxLength(), 4);
    const QByteArray data = QByteArray::fromHex("01AA55AA5512000B");
    BytePattern::Match match = pattern.find(data);
    QVERIFY(match.found());
    QCOMPARE(match.start, 3);  // 第一个 AA 55 后面是 AA 55，对不上 00
    QCOMPARE(match.length, 4);

    // | 隔开的几种：取最早出现的；同一个位置取先写的
    QVERIFY(BytePattern::parse("1F | 79", &pattern, &error));
    match = pattern.find(QByteArray::fromHex("00791F"));
    QCOMPARE(match.start, 1);
    QCOMPARE(match.alternative, 1);
    QVERIFY(BytePattern::parse("79 | ??", &pattern));
    QCOMPARE(pattern.find(QByteArray::fromHex("79")).alternative, 0);

    // 连着写、0x、逗号、单个数字都认
    QVERIFY(BytePattern::parse("0xAA,55 5 AA55", &pattern));
    QVERIFY(pattern.find(QByteArray::fromHex("AA5505AA55")).found());

    // ${变量:类型}：占几个字节、解出来的值(换算倒着算)
    QVERIFY(BytePattern::parse("AA 55 ${speed:i16le*10} ${mode:u8} ??", &pattern, &error));
    QCOMPARE(pattern.maxLength(), 6);
    const QByteArray frame = QByteArray::fromHex("00AA55DF05027E");
    match = pattern.find(frame);
    QCOMPARE(match.start, 1);
    const auto values = pattern.captures(match, frame);
    QCOMPARE(values.size(), 2);
    QCOMPARE(values.at(0), (QPair<QString, QString>{"speed", "150.3"}));
    QCOMPARE(values.at(1), (QPair<QString, QString>{"mode", "2"}));
    QCOMPARE(BytePattern::variableNames("AA ${speed:i16le} ${ mode : u8 } ${x}"), (QStringList{"speed", "mode"}));
    QVERIFY(BytePattern::hasUntypedVariable("AA ${x}"));
    QVERIFY(!BytePattern::hasUntypedVariable("AA ${x:u8}"));

    // 有符号、大端、浮点解出来对
    QVERIFY(BytePattern::parse("${a:i16be} ${b:f32le}", &pattern));
    const QByteArray numbers = QByteArray::fromHex("FFFE" "0000C03F");
    const auto decoded = pattern.captures(pattern.find(numbers), numbers);
    QCOMPARE(decoded.at(0).second, QString("-2"));
    QCOMPARE(decoded.at(1).second, QString("1.5"));

    // 写错的
    for (const char *bad : {"", "AA |", "GG", "ABC", "?", "${x}", "${x:int16}", "${1x:u8}", "${x:u8"}) {
        error.clear();
        QVERIFY2(!BytePattern::parse(bad, &pattern, &error), bad);
        QVERIFY2(!error.isEmpty(), bad);
    }
}

// 等待步骤按字节等：跨几次收到也能拼上、只看等待开始以后收到的、解出来的值存进变量、后面的判断拿等到的字节比
void TestAutomation::waitForBytes()
{
    // JSON 来回
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonDocument::fromJson(R"({"type": "wait", "bytes": "79 | 1F", "timeoutMs": 300})").object(),
                           step, "x", &error));
    QCOMPARE(step.bytes, QString("79 | 1F"));
    QCOMPARE(step.toJson().value("bytes").toString(), QString("79 | 1F"));
    QVERIFY(!step.toJson().contains("condition"));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "wait", "bytes": "GG"})").object(), step, "x", &error));
    QVERIFY(error.contains("bytes"));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "wait", "bytes": "79", "match": "OK"})").object(),
                            step, "x", &error));
    QVERIFY(Step::fromJson(QJsonDocument::fromJson(R"({"type": "wait", "bytes": "AA ${HEAD}"})").object(), step, "x", &error));

    FlowRunner runner;
    runner.setVariables(Variables{{"HEAD", "AA 55"}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Read", "steps": [
            {"type": "send", "data": "01", "format": "hex"},
            {"type": "wait", "bytes": "${HEAD} ${speed:i16le*10} ??", "timeoutMs": 2000, "saveAs": "FRAME"},
            {"type": "log", "message": "转速 ${speed}，整帧 ${FRAME}"}]},
        {"id": "Ack", "steps": [
            {"type": "send", "data": "7F", "format": "hex"},
            {"type": "wait", "bytes": "79 | 1F", "timeoutMs": 2000},
            {"type": "if", "condition": {"op": "==", "expected": "79"},
             "then": [{"type": "log", "message": "ACK"}], "else": [{"type": "return", "result": "fail"}]},
            {"type": "wait", "bytes": "79", "timeoutMs": 2000},
            {"type": "log", "message": "第二个 ACK"}]},
        {"id": "Lines", "steps": [
            {"type": "send", "data": "02", "format": "hex"},
            {"type": "wait", "bytes": "79", "timeoutMs": 200, "retries": 1, "resend": true}]}])json"));

    // 设备分几次回，前面带垃圾；发送之前收到的不算
    QList<QByteArray> chunks;
    QObject context;
    QObject::connect(&runner, &FlowRunner::sendRequested, &context, [&](const QByteArray &data) {
        QList<QByteArray> replies = chunks;
        if (data == QByteArray::fromHex("02")) {  // 只回文字行：按字节等的不看行
            QTimer::singleShot(5, &context, [&runner] { runner.feedLine("79"); });
            return;
        }
        int delay = 5;
        for (const QByteArray &chunk : replies) {
            QTimer::singleShot(delay, &context, [&runner, chunk] { runner.feedBytes(chunk); });
            delay += 5;
        }
    });
    runner.feedBytes(QByteArray::fromHex("AA55FFFF00"));  // 没在运行：不管
    chunks = {QByteArray::fromHex("0011AA"), QByteArray::fromHex("55DF"), QByteArray::fromHex("0599")};
    QStringList log;
    const FlowRunner::Result readResult = runFlow(runner, "Read", &log);
    QVERIFY2(readResult == FlowRunner::Result::Success, qPrintable(log.join(QLatin1Char(10))));
    QVERIFY2(log.contains("转速 150.3，整帧 AA 55 DF 05 99"), qPrintable(log.join('|')));
    QCOMPARE(runner.variables().value("speed"), QString("150.3"));

    // 两个 ACK 一次收到：第一个等待用掉 79，剩下的 79 给紧接着的第二个等待
    chunks = {QByteArray::fromHex("7979")};
    QCOMPARE(runFlow(runner, "Ack", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("ACK"));
    QVERIFY(log.contains("第二个 ACK"));
    // NACK：等到了 1F，判断走 else
    chunks = {QByteArray::fromHex("1F")};
    QCOMPARE(runFlow(runner, "Ack", &log), FlowRunner::Result::Failed);

    // 文字行不算，重试一次还是超时
    QCOMPARE(runFlow(runner, "Lines", &log), FlowRunner::Result::Timeout);
    QVERIFY(log.join('|').contains("字节 79"));

    // 存到的变量在配置里算定义过(后面能用 ${speed})
    AutomationStore store;
    QStringList errors;
    const QJsonObject config = QJsonDocument::fromJson(R"json({"flows": [{"id": "F", "steps": [
        {"type": "wait", "bytes": "AA ${speed:u8}", "timeoutMs": 100},
        {"type": "log", "message": "${speed}"}]}]})json").object();
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
}

void TestAutomation::storeVariables()
{
    // 用户的场景：目标 CRC 写在变量里，条件和要传的文件(文件区里按 CRC 命名)都用它
    const char *config = R"json({
      "variables": {"FLASH_TARGET": "0x1234"},
      "flows": [{"id": "Boot", "name": "检查固件", "steps": [
        {"type": "wait", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
         "condition": {"op": "!=", "compare": "number", "expected": "${FLASH_TARGET}"}, "timeoutMs": 1000},
        {"type": "transfer", "file": "${FLASH_TARGET}"},
        {"type": "log", "message": "已更新到 ${FLASH_TARGET}"}]}],
      "rules": [{"id": "OnBoot", "name": "上电", "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC"},
                 "condition": {"op": "!=", "compare": "number", "expected": "${FLASH_TARGET}"}, "startFlow": "Boot"}]
    })json";
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(QJsonDocument::fromJson(config).object(), nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.variables().value("FLASH_TARGET"), QString("0x1234"));

    // 编辑、保存用的那份保留 ${...}；运行用的那份换成了值
    QCOMPARE(store.flows().first().steps[1].file, QString("${FLASH_TARGET}"));
    QCOMPARE(store.runtimeFlows().first().steps[0].condition.expected, QString("0x1234"));
    QCOMPARE(store.runtimeFlows().first().steps[1].file, QString("0x1234"));
    QCOMPARE(store.runtimeFlows().first().steps[2].message, QString("已更新到 0x1234"));
    QCOMPARE(store.runtimeRules().first().condition.expected, QString("0x1234"));
    const QJsonObject saved = store.toJson();
    QCOMPARE(saved.value("variables").toObject().value("FLASH_TARGET").toString(), QString("0x1234"));
    QVERIFY(QJsonDocument(saved).toJson().contains("${FLASH_TARGET}"));

    // 运行用的那份真的能跑：规则按变量的值判断，流程传的是变量指向的文件
    RuleEngine engine;
    engine.setRules(store.runtimeRules());
    QCOMPARE(feed(engine, {"INV Flash CRC :0x1234", "INV Flash CRC :0xc722"}), (QList<int>{0, 1}));

    // 停用规则：两份都跟着变
    store.setRuleEnabled("OnBoot", false);
    QVERIFY(!store.rules().first().enabled);
    QVERIFY(!store.runtimeRules().first().enabled);

    // 改变量：换一份只改了 variables 的配置，条件和文件一起变
    QJsonObject changed = saved;
    changed.insert("variables", QJsonObject{{"FLASH_TARGET", "0xc722"}});
    QVERIFY(store.load(changed, nullptr, &errors));
    QCOMPARE(store.runtimeFlows().first().steps[1].file, QString("0xc722"));
    QCOMPARE(store.runtimeRules().first().condition.expected, QString("0xc722"));

    // 出错整份不换：变量没定义、换完以后不是数字、变量名不合法
    QJsonObject bad = saved;
    bad.remove("variables");
    QVERIFY(!store.load(bad, nullptr, &errors));
    QVERIFY(errors.join('\n').contains("FLASH_TARGET"));
    QVERIFY(errors.join('\n').contains("没有定义"));
    bad.insert("variables", QJsonObject{{"FLASH_TARGET", "abc"}});
    QVERIFY(!store.load(bad, nullptr, &errors));
    QVERIFY2(errors.join('\n').contains("代入变量后"), qPrintable(errors.join('\n')));
    // 只报变量的错，不连带报「规则要启动的流程不存在」(流程其实在，只是代入变量后不对)
    QVERIFY2(!errors.join('\n').contains("不存在"), qPrintable(errors.join('\n')));
    // 十六进制没写 0x：提示两种改法(写 0x，或者按文字比)
    QVERIFY2(errors.join('\n').contains("0xabc") && errors.join('\n').contains("按文字"), qPrintable(errors.join('\n')));
    bad.insert("variables", QJsonObject{{"FLASH_TARGET", "0x1"}, {"9x", "1"}});
    QVERIFY(!store.load(bad, nullptr, &errors));
    QVERIFY(errors.join('\n').contains("9x"));
    QCOMPARE(store.runtimeFlows().first().steps[1].file, QString("0xc722"));  // 还是上一份
}

void TestAutomation::fileTags()
{
    QCOMPARE(FileStore::parseTags(" 0x1234, Flash，Flash  v2 "), (QStringList{"0x1234", "Flash", "v2"}));
    QVERIFY(FileStore::parseTags("  ").isEmpty());

    FileStore files;
    FileEntry flash;
    flash.name = "主控固件";
    flash.path = "/tmp/a.bin";
    flash.tags = {"0x1234", "Flash"};
    const QString flashId = files.add(flash);
    FileEntry eeprom;
    eeprom.name = "EEPROM";
    eeprom.path = "/tmp/b.bin";
    eeprom.tags = {"0xc722", "Flash"};
    files.add(eeprom);

    // 按编号、名字、标签都能找到
    QCOMPARE(files.find(flashId), 0);
    QCOMPARE(files.find("EEPROM"), 1);
    QCOMPARE(files.find("0x1234"), 0);
    QCOMPARE(files.find("0xc722"), 1);
    // 两个文件带同一个标签：不知道传哪个，报错
    QString error;
    QCOMPARE(files.find("Flash", FileStore::Match::Any, &error), -1);
    QVERIFY2(error.contains("2 个文件") && error.contains("主控固件"), qPrintable(error));
    QCOMPARE(files.find("0x9999", FileStore::Match::Any, &error), -1);
    QVERIFY(error.contains("0x9999"));
    QCOMPARE(files.allTags(), (QStringList{"0x1234", "Flash", "0xc722"}));

    // 存出来再读回去，标签还在；没有标签的不写 "tags"(以前的布局文件照样读)
    FileStore copy;
    copy.loadJson(files.toJson());
    QCOMPARE(copy.at(0).tags, flash.tags);
    FileEntry plain;
    plain.name = "x";
    FileStore one;
    one.add(plain);
    QVERIFY(!one.toJson().at(0).toObject().contains("tags"));

    // 流程里的传输步骤写变量，变量的值是标签：显示成运行时再找
    Flow flow;
    QVERIFY(Flow::fromJson(QJsonDocument::fromJson(R"({"id": "A", "steps": [
        {"type": "transfer", "file": "${FLASH_TARGET}"}, {"type": "transfer", "file": "0x1234"}]})").object(), flow, nullptr));
    QCOMPARE(describeStep(flow.steps[0], nullptr, nullptr, &files), QString("${FLASH_TARGET}"));  // 运行时才知道是哪个文件
    QCOMPARE(describeStep(flow.steps[1], nullptr, nullptr, &files), QString("标签「0x1234」→「主控固件」 · YMODEM"));
}

void TestAutomation::profilesMigrateAirchicoTargets()
{
    auto layout = QJsonDocument::fromJson(R"json({
      "profiles":{"current":"p1","list":[
        {"id":"p1","name":"airchico","automation":{
          "flows":[{"id":"BootCheck","name":"固件更新","steps":[
            {"type":"transfer","file":"${FLASH_TARGET}","fileBy":"tag"}]}],
          "variables":{"FLASH_TARGET":"b76a","EEPROM_TARGET":{"value":"3","static":true},"OTHER":"x"}}},
        {"id":"p2","name":"airchico (2)","automation":{
          "flows":[{"id":"BootCheck","steps":[]}],"variables":{"FLASH_TARGET":"abc"}}}
      ]}
    })json").object();
    const auto original = layout;
    ProfileStore::migrateAirchicoTargets(layout);
    AutomationStore store;
    FileStore files;
    CommandStore commands;
    ProfileStore profiles(&store, &files, &commands);
    QVERIFY(profiles.restore(layout).isEmpty());
    QCOMPARE(store.variables().value("FLASH_TARGET"), QString("b76a"));
    QCOMPARE(store.variables().value("EEPROM_TARGET"), QString("3"));
    QVERIFY(store.isKept("EEPROM_TARGET"));
    QVERIFY(!store.variableInputSettings("FLASH_TARGET").caseSensitive);
    QVERIFY(!store.variableInputSettings("EEPROM_TARGET").caseSensitive);
    QVERIFY(!store.runtimeFlows().first().steps.front().fileCaseSensitive);
    QVERIFY(store.variableInputSettings("OTHER").caseSensitive);
    QCOMPARE(profiles.at(1).automation.value("variables").toObject().value("FLASH_TARGET"), QJsonValue("abc"));

    layout = original;
    layout.insert("airchicoTargetCaseMigrated", true);
    const auto saved = layout;
    ProfileStore::migrateAirchicoTargets(layout);
    QCOMPARE(layout, saved);
}

void TestAutomation::defaultFirmwareTargets()
{
    QFile file(QStringLiteral(VELIX_DOCS_DIR "/../assets/defaults/airchico.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto profile = QJsonDocument::fromJson(file.readAll()).object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(profile.value("automation").toObject(), nullptr, &errors), qPrintable(errors.join('\n')));
    for (const auto &name : {QStringLiteral("EEPROM_TARGET"), QStringLiteral("FLASH_TARGET")}) {
        QVERIFY(store.isKept(name));
        QVERIFY(!store.variableInputSettings(name).caseSensitive);
    }
}

void TestAutomation::variableCaseSensitivity()
{
    const auto config = QJsonDocument::fromJson(R"json({
      "variables": {"CRC":{"value":"d4e5","static":true,"caseSensitive":false},
                    "FW":{"value":"flash","caseSensitive":false}, "OLD":"flash"},
      "flows":[{"id":"Boot","steps":[
        {"type":"if","variable":"CRC","condition":{"op":"==","expected":"D4E5"},
         "then":[{"type":"transfer","file":"${CRC}","fileBy":"tag"}]},
        {"type":"transfer","file":"${FW}.bin","fileBy":"name"},
        {"type":"log","message":"${FW}"}]}],
      "rules":[{"id":"Check","name":"CRC","condition":{"op":"==","expected":"${CRC}"},"startFlow":"Boot"}]
    })json").object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QVERIFY(store.variableInputSettings("OLD").caseSensitive);
    QVERIFY(store.flows().first().steps[0].condition.caseSensitive);
    QVERIFY(!store.runtimeFlows().first().steps[0].condition.caseSensitive);
    QCOMPARE(store.runtimeFlows().first().steps[2].message, QString("flash"));
    QVERIFY(store.load(store.toJson(), nullptr, &errors));
    QVERIFY(store.setSharedValue("CRC", "D4e5"));
    QVERIFY(evaluate(store.runtimeRules().first().condition, QString("d4E5")).matched);
    QCOMPARE(store.variables().value("CRC"), QString("D4e5"));

    FileStore files;
    FileEntry fw;
    fw.name = "FLASH.BIN";
    fw.tags = {"D4E5"};
    fw.path = QCoreApplication::applicationFilePath();
    const QString id = files.add(fw);
    QCOMPARE(files.find("d4e5", FileStore::Match::Tag), -1);
    QVERIFY(transferProblems(store.runtimeFlows(), "Boot", files, store.variables()).isEmpty());
    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    QStringList requested;
    connect(&runner, &FlowRunner::transferRequested, &runner, [&](const QString &key) {
        requested.append(key);
        QTimer::singleShot(0, &runner, [&runner] { runner.transferFinished(true, {}); });
    });
    QCOMPARE(runFlow(runner, "Boot"), FlowRunner::Result::Success);
    QCOMPARE(requested, (QStringList{id, id}));

    FileStore::Scope scope;
    scope.caseSensitive = false;
    FileEntry named;
    named.name = "d4E5";
    files.add(named);
    QCOMPARE(files.find("D4e5", FileStore::Match::Any, scope), -1);
    QCOMPARE(files.find("D4e5", FileStore::Match::Name, scope), 1);
    QCOMPARE(files.find("D4e5", FileStore::Match::Tag, scope), 0);
    fw.name = "Other";
    fw.tags = {"d4e5"};
    files.add(fw);
    QCOMPARE(transferProblems(store.runtimeFlows(), "Boot", files, store.variables()).size(), 1);
    requested.clear();
    QCOMPARE(runFlow(runner, "Boot"), FlowRunner::Result::Failed);
    QVERIFY(requested.isEmpty());
}

void TestAutomation::variableFileBy()
{
    // 文件名和标签撞了：只按标签找时，不会被同名文件抢走
    FileStore files;
    FileEntry named;
    named.name = "0x1234";
    files.add(named);
    FileEntry tagged;
    tagged.name = "主控固件";
    tagged.tags = {"0x1234"};
    files.add(tagged);
    QCOMPARE(files.find("0x1234"), 0);                            // 都找：名字优先
    QCOMPARE(files.find("0x1234", FileStore::Match::Tag), 1);     // 只按标签
    QCOMPARE(files.find("主控固件", FileStore::Match::Name), 1);
    QString error;
    QCOMPARE(files.find("主控固件", FileStore::Match::Tag, &error), -1);
    QVERIFY(error.contains("标签"));

    // 老配置：变量写成 {"value", "fileBy"}。读进来时挪到用它的传输步骤上(包括 if 分支里的)，变量变回普通变量
    const char *config = R"json({
      "variables": {"FLASH_TARGET": {"value": "0x1234", "fileBy": "tag"}, "OTHER": "x"},
      "flows": [{"id": "Boot", "steps": [
        {"type": "transfer", "file": "${FLASH_TARGET}"},
        {"type": "transfer", "file": "${OTHER}"},
        {"type": "transfer", "file": "${ FLASH_TARGET }", "fileBy": "name"},
        {"type": "if", "condition": {"op": "exists"}, "then": [{"type": "transfer", "file": "${FLASH_TARGET}"}]}]}]
    })json";
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(QJsonDocument::fromJson(config).object(), nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.variables().value("FLASH_TARGET"), QString("0x1234"));
    const Flow &runtime = store.runtimeFlows().first();
    QCOMPARE(runtime.steps[0].file, QString("0x1234"));
    QCOMPARE(runtime.steps[0].fileBy, FileStore::Match::Tag);
    QCOMPARE(runtime.steps[1].fileBy, FileStore::Match::Any);
    QCOMPARE(runtime.steps[2].fileBy, FileStore::Match::Name);  // 步骤自己写了就用自己的
    QCOMPARE(runtime.steps[3].thenSteps[0].fileBy, FileStore::Match::Tag);
    QCOMPARE(store.flows().first().steps[0].fileBy, FileStore::Match::Tag);  // 配置里那份也挪过去了(保存时就写在步骤上)

    // 保存：变量就是普通变量，fileBy 写在传输步骤上；读回来一样
    const QJsonObject saved = store.toJson().value("variables").toObject();
    QCOMPARE(saved.value("FLASH_TARGET").toString(), QString("0x1234"));
    QCOMPARE(saved.value("OTHER").toString(), QString("x"));
    const QJsonArray savedSteps = store.toJson().value("flows").toArray().at(0).toObject().value("steps").toArray();
    QCOMPARE(savedSteps.at(0).toObject().value("fileBy").toString(), QString("tag"));
    QVERIFY(!savedSteps.at(1).toObject().contains("fileBy"));
    QCOMPARE(savedSteps.at(2).toObject().value("fileBy").toString(), QString("name"));
    AutomationStore copy;
    QVERIFY(copy.load(store.toJson(), nullptr, nullptr));
    QCOMPARE(copy.toJson(), store.toJson());

    // 执行引擎把 fileBy 交给主窗口
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    QList<FileStore::Match> requested;
    QObject context;
    QObject::connect(&runner, &FlowRunner::transferRequested, &context,
                     [&](const QString &, bool, const QJsonObject &, FileStore::Match by) {
                         requested.append(by);
                         QTimer::singleShot(0, &context, [&runner] { runner.transferFinished(true, QString()); });
                     });
    QCOMPARE(runFlow(runner, "Boot"), FlowRunner::Result::Success);
    QCOMPARE(requested, (QList<FileStore::Match>{FileStore::Match::Tag, FileStore::Match::Any, FileStore::Match::Name,
                                                  FileStore::Match::Tag}));

    // 写错了
    QJsonObject bad = QJsonDocument::fromJson(config).object();
    bad.insert("variables", QJsonObject{{"FLASH_TARGET", QJsonObject{{"value", "1"}, {"fileBy", "path"}}}, {"OTHER", "x"}});
    QVERIFY(!store.load(bad, nullptr, &errors));
    QVERIFY(errors.join('\n').contains("fileBy"));
}

void TestAutomation::fileFoldersAndSearch()
{
    FileStore files;
    auto add = [&](const QString &name, const QString &folder, const QStringList &tags, const QString &path) {
        FileEntry e;
        e.name = name;
        e.folder = folder;
        e.tags = tags;
        e.path = path;
        return files.add(e);
    };
    const QString v1 = add("主控固件 v1", "主控 Flash", {"0x1234"}, "/fw/app_v1.bin");
    add("EEPROM 默认", "EEPROM", {"0x7613"}, "/fw/ee.bin");
    add("临时", "", {}, "/tmp/test.hex");
    add("主控固件 v2", "主控 Flash", {"0x5678"}, "/fw/app_v2.bin");

    // 文件夹按出现的先后(用户可以拖动调整)，未分类(空字符串)在最后
    QCOMPARE(files.folders(), (QStringList{"主控 Flash", "EEPROM", ""}));

    // 搜索：名字、标签、文件夹、电脑上的文件名，不分大小写
    auto found = [&](const QString &text) {
        QStringList names;
        for (int i = 0; i < files.count(); ++i) {
            if (FileStore::matches(files.at(i), text))
                names.append(files.at(i).name);
        }
        return names;
    };
    QCOMPARE(found("56"), QStringList{"主控固件 v2"});        // 标签
    QCOMPARE(found("flash"), (QStringList{"主控固件 v1", "主控固件 v2"}));  // 文件夹
    QCOMPARE(found(".HEX"), QStringList{"临时"});             // 电脑上的文件名
    QCOMPARE(found("  ").size(), 4);                          // 空的都显示

    // 标签打在谁身上：编辑文件时排除自己
    QCOMPARE(files.tagOwner("0x1234"), 0);
    QCOMPARE(files.tagOwner("0x1234", v1), -1);
    QCOMPARE(files.tagOwner("0x9999"), -1);

    // 文件夹存进去、读回来；没有文件夹的不写 "folder"
    FileStore copy;
    copy.loadJson(files.toJson());
    QCOMPARE(copy.at(0).folder, QString("主控 Flash"));
    const QJsonArray saved = files.toJson();
    QVERIFY(!saved.at(saved.size() - 2).toObject().contains("folder"));  // 「临时」没有文件夹

    // 软件里的文件夹：新建空文件夹、改名(里面的文件跟着改)、删除(文件挪到未分类)
    QCOMPARE(files.addFolder("老化测试"), QString("老化测试"));
    QVERIFY(files.addFolder("老化测试").isEmpty());   // 重名
    QVERIFY(files.addFolder("  ").isEmpty());
    QVERIFY(files.addFolder("a/b").isEmpty());        // 名字里不能有 /
    QVERIFY(files.folders().contains("老化测试"));  // 空的也在
    FileStore withEmpty;
    withEmpty.loadJson(files.toJson());          // 空文件夹也存得下来
    QVERIFY(withEmpty.folders().contains("老化测试"));
    QCOMPARE(withEmpty.count(), 4);              // 文件夹不算文件

    QVERIFY(files.renameFolder("主控 Flash", "主控"));
    QCOMPARE(files.at(0).folder, QString("主控"));
    QVERIFY(!files.folders().contains("主控 Flash"));
    QVERIFY(!files.renameFolder("主控", "EEPROM"));  // 新名字已经有了

    files.moveToFolder(v1, "老化测试");
    QCOMPARE(files.at(0).folder, QString("老化测试"));
    // 「主控」里最后一个文件被挪走：文件夹还在(变成空的)，要删除文件夹才没
    QVERIFY(files.folders().contains("主控"));
    files.moveToFolder(files.at(3).id, "新建的");   // 挪进一个新名字：文件夹自动有了
    QVERIFY(files.folders().contains("新建的"));
    QVERIFY(files.folders().contains("主控"));
    files.removeFolder("老化测试");
    QCOMPARE(files.at(0).folder, QString());     // 文件还在，挪到未分类
    QCOMPARE(files.count(), 4);
    QVERIFY(!files.folders().contains("老化测试"));
}

void TestAutomation::nestedFolders()
{
    FileStore files;
    QCOMPARE(files.addFolder("主控"), QString("主控"));
    QCOMPARE(files.addFolder("Flash", "主控"), QString("主控/Flash"));
    QCOMPARE(files.addFolder("EEPROM", "主控"), QString("主控/EEPROM"));
    QCOMPARE(files.addFolder("驱动板"), QString("驱动板"));
    QCOMPARE(FileStore::folderName("主控/Flash"), QString("Flash"));
    QCOMPARE(FileStore::folderParent("主控/Flash"), QString("主控"));
    QCOMPARE(FileStore::folderDepth("主控/Flash"), 1);
    QCOMPARE(files.folders(), (QStringList{"主控", "主控/Flash", "主控/EEPROM", "驱动板"}));

    FileEntry fw;
    fw.name = "固件";
    fw.folder = "主控/Flash";
    const QString fwId = files.add(fw);
    FileEntry deep;
    deep.name = "深处";
    deep.folder = "驱动板/备份/旧版";  // 放进还没建的几层：上面几层自动有了
    files.add(deep);
    QVERIFY(files.folders().contains("驱动板/备份"));

    // 调顺序：驱动板挪到主控前面；EEPROM 挪到 Flash 前面
    QVERIFY(files.moveFolder("驱动板", QString(), "主控"));
    QCOMPARE(files.folders().first(), QString("驱动板"));
    QVERIFY(files.moveFolder("主控/EEPROM", "主控", "主控/Flash"));
    QCOMPARE(files.folders(), (QStringList{"驱动板", "驱动板/备份", "驱动板/备份/旧版", "主控", "主控/EEPROM", "主控/Flash"}));
    // 放到后面：驱动板放到主控后面(跳过主控的子文件夹)
    QVERIFY(files.moveFolder("驱动板", QString(), "主控", true));
    QCOMPARE(files.folders().mid(0, 3), (QStringList{"主控", "主控/EEPROM", "主控/Flash"}));

    // 挪进去：Flash 连同里面的文件挪进驱动板
    QVERIFY(files.moveFolder("主控/Flash", "驱动板"));
    QCOMPARE(files.at(files.indexOf(fwId)).folder, QString("驱动板/Flash"));
    // 不能挪进自己里面；那一层已经有同名的不行
    QVERIFY(!files.moveFolder("驱动板", "驱动板/备份"));
    files.addFolder("Flash", "主控");
    QVERIFY(!files.moveFolder("驱动板/Flash", "主控"));

    // 改名：子文件夹、文件跟着改
    QVERIFY(files.renameFolder("驱动板", "驱动"));
    QCOMPARE(files.at(files.indexOf(fwId)).folder, QString("驱动/Flash"));
    QVERIFY(files.folders().contains("驱动/备份/旧版"));
    QVERIFY(!files.renameFolder("驱动", "主控"));

    // 删除：里面的东西往上挪一层
    files.removeFolder("驱动/备份");
    QVERIFY(files.folders().contains("驱动/旧版"));
    QCOMPARE(files.at(1).folder, QString("驱动/旧版"));
    files.removeFolder("驱动");
    QCOMPARE(files.at(files.indexOf(fwId)).folder, QString("Flash"));  // 驱动/Flash → Flash(最上层)

    // 存进去、读回来：层级和顺序都在
    FileStore copy;
    copy.loadJson(files.toJson());
    QCOMPARE(copy.folders(), files.folders());
}

// docs/automation.schema.json(给 AI 的字段说明)要跟引擎一致：
//   1. 文档里的例子、内置示例、以及它们读进来再存出去的样子，都符合 Schema(Schema 不比引擎严)
//   2. Schema 里列出的步骤类型、运算符、取值方式、传输协议，引擎都认；步骤类型一个不少(Schema 不漏)
//   3. 校验器自己也真的会报错(防止它什么都放过)
void TestAutomation::schemaMatchesEngine()
{
    const QJsonObject schema = loadSchema();
    QVERIFY(!schema.isEmpty());

    QList<QJsonObject> configs = docExamples("automation-json-reference.md") + docExamples("automation-ai-spec.md");
    configs.append(AutomationStore::example());
    QVERIFY(configs.size() >= 5);
    for (const QJsonObject &config : std::as_const(configs)) {
        QStringList errors = schemaErrors(config);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join('\n')));
        AutomationStore store;
        QVERIFY(store.load(config, nullptr, nullptr));
        errors = schemaErrors(store.toJson());  // 程序自己存出来的也要符合
        QVERIFY2(errors.isEmpty(), qPrintable(errors.join('\n')));
    }

    // 步骤类型：Schema 里的 = 引擎里的
    const QJsonObject defs = schema.value("$defs").toObject();
    QStringList schemaTypes;
    for (const QJsonValue &ref : defs.value("step").toObject().value("anyOf").toArray()) {
        const QString def = ref.toObject().value("$ref").toString().section('/', -1);
        schemaTypes.append(defs.value(def).toObject().value("properties").toObject().value("type").toObject().value("const").toString());
    }
    QStringList engineTypes;
    // 枚举从 0 连着排：一直数到没有名字的那个(新加的步骤类型自动算进来)
    for (int t = 0; !stepTypeName(Step::Type(t)).isEmpty(); ++t)
        engineTypes.append(stepTypeName(Step::Type(t)));
    schemaTypes.sort();
    engineTypes.sort();
    QCOMPARE(schemaTypes, engineTypes);

    // 运算符、取值方式、传输协议：Schema 里的引擎都认
    const QJsonObject conditionProps = defs.value("condition").toObject().value("properties").toObject();
    for (const QJsonValue &op : conditionProps.value("op").toObject().value("enum").toArray()) {
        Condition c;
        QString error;
        QVERIFY2(Condition::fromJson(QJsonObject{{"op", op}, {"expected", "1"}}, c, &error), qPrintable(op.toString() + error));
    }
    const QHash<QString, QJsonObject> extractSamples = {
        {"whole_line", {}}, {"after_keyword", {{"keyword", "K"}}}, {"split", {{"delimiter", ","}}},
        {"fixed", {}}, {"regex", {{"pattern", "a"}}}, {"json", {{"path", "a"}}},
        {"channel", {{"channel", "温度"}}}};
    const QJsonObject extractProps = defs.value("extract").toObject().value("properties").toObject();
    for (const QJsonValue &mode : extractProps.value("mode").toObject().value("enum").toArray()) {
        QVERIFY2(extractSamples.contains(mode.toString()), qPrintable(mode.toString()));
        QJsonObject json = extractSamples.value(mode.toString());
        json.insert("mode", mode);
        Extract e;
        QString error;
        QVERIFY2(Extract::fromJson(json, e, &error), qPrintable(mode.toString() + error));
    }
    const QJsonObject transferProps = defs.value("transferOptions").toObject().value("properties").toObject();
    for (const QJsonValue &protocol : transferProps.value("protocol").toObject().value("enum").toArray()) {
        TransferOptions options;
        QVERIFY2(TransferOptions::fromJson(QJsonObject{{"protocol", protocol}}, options, nullptr), qPrintable(protocol.toString()));
    }

    // 校验器会报错：多写的字段、不认识的运算符、wait 什么都没写
    const QJsonObject bad = QJsonDocument::fromJson(R"({"flows": [{"id": "A", "bogus": 1, "steps": [
        {"type": "wait"}, {"type": "if", "condition": {"op": "~="}}]}]})").object();
    const QString errors = schemaErrors(bad).join('\n');
    QVERIFY2(errors.contains("bogus") && errors.contains("steps[0]") && errors.contains("steps[1]"), qPrintable(errors));
}


// 循环 times 遍：里面的发送、等待执行 3 遍
void TestAutomation::flowRepeatTimes()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Loop", "steps": [
        {"type": "repeat", "times": 3, "steps": [
            {"type": "send", "data": "ping"},
            {"type": "wait", "match": "pong", "timeoutMs": 500}]},
        {"type": "log", "message": "循环完了"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("ping\r\n", {"pong"});
    QStringList log;
    QCOMPARE(runFlow(runner, "Loop", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received.size(), 3);
    QVERIFY(log.contains("第 3/3 遍"));
    QVERIFY(log.contains("循环完了"));
}

// 循环到 until 满足：设备前两次回 BUSY，第三次回 READY
void TestAutomation::flowRepeatUntil()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Poll", "steps": [
        {"type": "repeat", "until": {"condition": {"op": "contains", "expected": "READY"}}, "steps": [
            {"type": "send", "data": "status"},
            {"type": "wait", "match": "STATE", "timeoutMs": 500}]}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("status\r\n", {"STATE BUSY"});
    int sends = 0;
    QObject::connect(&runner, &FlowRunner::sendRequested, &device.context, [&] {
        if (++sends == 2)
            device.replies.insert("status\r\n", {"STATE READY"});  // 第 3 次发送起回 READY
    });
    QCOMPARE(runFlow(runner, "Poll"), FlowRunner::Result::Success);
    QCOMPARE(device.received.size(), 3);
}

// 等待超时跳回前面重新发：第一次设备装没听见
void TestAutomation::flowGotoOnTimeout()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Ask", "steps": [
        {"type": "log", "id": "start", "message": "开始"},
        {"type": "send", "id": "ask", "data": "status"},
        {"type": "wait", "match": "OK", "timeoutMs": 50, "onTimeout": "goto", "goto": "ask"},
        {"type": "log", "message": "收到"}]}])json"));
    FakeDevice device(runner);
    device.ignoreFirst = 1;
    device.replies.insert("status\r\n", {"OK"});
    QStringList log;
    QCOMPARE(runFlow(runner, "Ask", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received.size(), 2);
    QCOMPARE(log.count("开始"), 1);  // 跳到 ask，不是从头来
    QVERIFY(log.contains("收到"));
}

// goto 从循环里的判断分支跳出去：不用等 100 遍
void TestAutomation::flowGotoOutOfRepeat()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Find", "steps": [
        {"type": "repeat", "times": 100, "steps": [
            {"type": "send", "data": "next"},
            {"type": "wait", "match": "ITEM", "timeoutMs": 500},
            {"type": "if", "condition": {"op": "contains", "expected": "done"},
             "then": [{"type": "goto", "target": "after"}]}]},
        {"type": "log", "message": "没找到"},
        {"type": "log", "id": "after", "message": "找到了"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("next\r\n", {"ITEM a"});
    int sends = 0;
    QObject::connect(&runner, &FlowRunner::sendRequested, &device.context, [&] {
        if (++sends == 3)
            device.replies.insert("next\r\n", {"ITEM done"});
    });
    QStringList log;
    QCOMPARE(runFlow(runner, "Find", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received.size(), 4);
    QVERIFY(log.contains("找到了"));
    QVERIFY(!log.contains("没找到"));
}

// saveAs 存下取到的值，set 拼出新值，后面的发送、日志、判断都用运行时的值
void TestAutomation::flowSetAndSaveAs()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Ver", "steps": [
        {"type": "send", "data": "ver"},
        {"type": "wait", "extract": {"mode": "after_keyword", "keyword": "VER ", "position": 1},
         "condition": {"op": "exists"}, "timeoutMs": 500, "saveAs": "V"},
        {"type": "set", "name": "TAG", "value": "fw-${V}"},
        {"type": "send", "data": "check ${TAG}"},
        {"type": "log", "message": "版本 ${V}"},
        {"type": "if", "variable": "TAG", "condition": {"op": "==", "expected": "fw-1.2"},
         "then": [{"type": "log", "message": "变量判断满足"}]},
        {"type": "if", "variable": "V", "condition": {"op": ">=", "expected": "1.5"},
         "then": [{"type": "log", "message": "不该满足"}]}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("ver\r\n", {"VER 1.2"});
    QStringList log;
    QCOMPARE(runFlow(runner, "Ver", &log), FlowRunner::Result::Success);
    QCOMPARE(device.received.last(), QByteArray("check fw-1.2\r\n"));
    QVERIFY(log.contains("版本 1.2"));
    QVERIFY(log.contains("变量判断满足"));
    QVERIFY(!log.contains("不该满足"));
    QCOMPARE(runner.variables().value("V"), QStringLiteral("1.2"));
}

// 全局变量也被 set 改的：读配置时不换，运行时全局的值是初值；每次运行重新从初值开始
// 运行前问的变量、可选值、数字范围
void TestAutomation::askedVariables()
{
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "variables": {
            "SN": {"value": "", "ask": true, "label": "板子序列号"},
            "MODEL": {"value": "A", "ask": true, "choices": ["A", "B"]},
            "VOLT": {"value": 12, "min": 0, "max": 24},
            "UNUSED": {"value": "", "ask": true}},
        "flows": [
            {"id": "Main", "steps": [{"type": "log", "message": "${SN}"}, {"type": "call", "flow": "Sub"}]},
            {"id": "Sub", "steps": [{"type": "if", "condition": {"op": "==", "expected": "${MODEL}"},
                                     "then": [{"type": "send", "data": "V ${VOLT}"}]}]}]})json").object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.variableInput("SN").label, QString("板子序列号"));
    QCOMPARE(store.variableInput("MODEL").choices, (QStringList{"A", "B"}));
    QCOMPARE(*store.variableInput("VOLT").max, 24.0);
    // Main 连同子流程 Sub 用到的、要问的：SN、MODEL(VOLT 不问，UNUSED 没用到)
    QCOMPARE(store.askVariables("Main"), (QStringList{"MODEL", "SN"}));
    QCOMPARE(store.askVariables("Sub"), QStringList{"MODEL"});

    // 存回去再读：设置都还在
    AutomationStore copy;
    QVERIFY(copy.load(store.toJson(), nullptr, &errors));
    QCOMPARE(copy.askVariables("Main"), (QStringList{"MODEL", "SN"}));
    QCOMPARE(*copy.variableInput("VOLT").min, 0.0);

    // 填值：不合规矩的整批不改
    QString error;
    QVERIFY(!store.setVariableValues({{"SN", "001"}, {"MODEL", "C"}}, &error));
    QVERIFY(error.contains("C"));
    QCOMPARE(store.variables().value("SN"), QString());
    QVERIFY(!store.setVariableValues({{"VOLT", "30"}}, &error));
    QVERIFY(!store.setVariableValues({{"VOLT", "abc"}}, &error));
    QSignalSpy runtime(&store, &AutomationStore::runtimeValuesChanged);
    QVERIFY2(store.setVariableValues({{"SN", "001"}, {"MODEL", "B"}, {"VOLT", "5"}}, &error), qPrintable(error));
    QCOMPARE(store.variables().value("MODEL"), QString("B"));
    QCOMPARE(runtime.size(), 1);
    // 运行用的那份已经换成新值
    QCOMPARE(store.runtimeFlows().at(0).steps.at(0).message, QString("001"));

    // 控件绑定变量：变成共享的(保留)，存进配置；没有的变量绑不上
    QVERIFY(!store.isKept("VOLT"));
    QSignalSpy saved(&store, &AutomationStore::changed);
    QVERIFY(store.share("VOLT"));
    QVERIFY(store.isKept("VOLT"));
    QCOMPARE(saved.size(), 1);
    QVERIFY(store.share("VOLT"));  // 已经是了：不再发
    QCOMPARE(saved.size(), 1);
    QVERIFY(!store.share("NOPE"));
    QVERIFY(store.toJson().value("variables").toObject().value("VOLT").toObject().value("static").toBool());

    // 全局当前值可以来自别的流程，输入范围只检查询问时提交的值。
    const auto outside = QJsonDocument::fromJson(R"({"variables": {"V": {"value": 30, "max": 24}}})").object();
    QVERIFY(copy.load(outside, nullptr, &errors));
    QVERIFY(!copy.setVariableValues({{"V", "30"}}));
    for (const char *bad : {R"({"variables": {"V": {"value": 1, "min": 5, "max": 2}}})",
                            R"({"variables": {"V": {"value": 1, "min": "0"}}})",
                            R"({"variables": {"V": {"value": "A", "choices": ["A"], "max": 2}}})"}) {
        errors.clear();
        QVERIFY2(!copy.load(QJsonDocument::fromJson(bad).object(), nullptr, &errors), bad);
        QVERIFY(!errors.isEmpty());
    }
}

// 规则的别的来源：收到字节、定时、设备断开
void TestAutomation::ruleSources()
{
    auto rule = [](const char *json) {
        Rule out;
        QString error;
        if (!Rule::fromJson(QJsonDocument::fromJson(json).object(), out, &error))
            qFatal("规则写错了：%s", qPrintable(error));
        return out;
    };
    const Rule bytes = rule(R"({"id": "b", "source": "bytes", "bytes": "79 | 1F", "startFlow": "F"})");
    const Rule timer = rule(R"({"id": "t", "source": "timer", "intervalMs": 100, "startFlow": "F"})");
    const Rule gone = rule(R"({"id": "d", "source": "disconnect", "startFlow": "F"})");
    QCOMPARE(bytes.source, Rule::Source::Bytes);
    QCOMPARE(timer.intervalMs, 100);
    // 存回去再读一样
    Rule copy;
    QVERIFY(Rule::fromJson(bytes.toJson(), copy, nullptr));
    QCOMPARE(copy.bytes, QString("79 | 1F"));
    QVERIFY(!bytes.toJson().contains("condition"));
    QVERIFY(Rule::fromJson(timer.toJson(), copy, nullptr));
    QCOMPARE(copy.source, Rule::Source::Timer);
    // 写错的
    QString error;
    for (const char *bad : {R"({"id": "x", "source": "bytes", "bytes": "GG", "startFlow": "F"})",
                            R"({"id": "x", "source": "bytes", "bytes": "AA ${v:u8}", "startFlow": "F"})",
                            R"({"id": "x", "source": "timer", "intervalMs": 10, "startFlow": "F"})",
                            R"({"id": "x", "source": "radio", "startFlow": "F"})"}) {
        QVERIFY2(!Rule::fromJson(QJsonDocument::fromJson(bad).object(), copy, &error), bad);
        QVERIFY(!error.isEmpty());
    }

    RuleEngine engine;
    engine.setRules({bytes, timer, gone});
    QSignalSpy triggered(&engine, &RuleEngine::triggered);
    // 字节：分两次收到也能拼上；一批里有两处对上就触发两次；文字行不看
    engine.feedLine("79");
    engine.feedBytes(QByteArray::fromHex("0007"));
    engine.feedBytes(QByteArray::fromHex("9F1F79"));
    QCOMPARE(triggered.size(), 2);
    QCOMPARE(triggered.at(0).at(0).toString(), QString("b"));
    QCOMPARE(triggered.at(0).at(2).toString(), QString("1F"));
    QCOMPARE(triggered.at(1).at(3).toString(), QString("79"));
    // 有流程在跑：不触发
    engine.setBusy(true);
    engine.feedBytes(QByteArray::fromHex("79"));
    QCOMPARE(triggered.size(), 2);
    engine.setBusy(false);

    // 断开
    engine.feedDisconnect();
    QCOMPARE(triggered.size(), 3);
    QCOMPARE(triggered.last().at(0).toString(), QString("d"));

    // 定时：没连着(不活动)时不走；连着每 100 ms 一次
    triggered.clear();
    QTest::qWait(250);
    QCOMPARE(triggered.size(), 0);
    engine.setTimersActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(triggered.size() >= 2, 2000);
    QCOMPARE(triggered.first().at(0).toString(), QString("t"));
    engine.setTimersActive(false);
    const auto count = triggered.size();
    QTest::qWait(250);
    QCOMPARE(triggered.size(), count);
    // 规则换掉(定时规则没了)：定时器跟着删
    engine.setRules({bytes});
    engine.setTimersActive(true);
    QTest::qWait(250);
    QCOMPARE(triggered.size(), count);
}

// 记录到表格：新文件先写 BOM 和表头，以后只追加；格子里有逗号、引号的加引号；相对路径放在记录文件夹
void TestAutomation::recordStep()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QCOMPARE(RecordFile::escape("a,b"), QString("\"a,b\""));
    QCOMPARE(RecordFile::escape("说\"好\""), QString("\"说\"\"好\"\"\""));
    QCOMPARE(RecordFile::escape("plain"), QString("plain"));

    FlowRunner runner;
    runner.setRecordFolder(dir.filePath("测试记录"));
    runner.setVariables(Variables{{"SN", "001"}, {"BATCH", "B7"}});
    runner.setFlows(makeFlows(R"json([{"id": "R", "steps": [
        {"type": "record", "file": "${BATCH}.csv", "time": false,
         "columns": [{"name": "序列号", "value": "${SN}"}, {"name": "备注", "value": "a,b"}]}]}])json"));
    QCOMPARE(runFlow(runner, "R"), FlowRunner::Result::Success);
    runner.setVariables(Variables{{"SN", "002"}, {"BATCH", "B7"}});
    QCOMPARE(runFlow(runner, "R"), FlowRunner::Result::Success);
    QFile file(dir.filePath("测试记录/B7.csv"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("\xEF\xBB\xBF") + QString("序列号,备注\r\n001,\"a,b\"\r\n002,\"a,b\"\r\n").toUtf8());
    file.close();

    // 第一列写时间
    runner.setFlows(makeFlows(R"json([{"id": "T", "steps": [
        {"type": "record", "file": "t.csv", "columns": [{"name": "结果", "value": "通过"}]}]}])json"));
    QCOMPARE(runFlow(runner, "T"), FlowRunner::Result::Success);
    QFile timed(dir.filePath("测试记录/t.csv"));
    QVERIFY(timed.open(QIODevice::ReadOnly));
    const QStringList lines = QString::fromUtf8(timed.readAll()).split("\r\n", Qt::SkipEmptyParts);
    QVERIFY(lines.at(0).endsWith("时间,结果"));
    QVERIFY(QRegularExpression("^\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d,通过$").match(lines.at(1)).hasMatch());

    // 写不进去(路径是个文件夹)：默认流程失败；onFail continue 接着走
    QDir().mkpath(dir.filePath("测试记录/dir.csv"));
    runner.setFlows(makeFlows(R"json([
        {"id": "Bad", "steps": [{"type": "record", "file": "dir.csv", "columns": [{"name": "a"}]}]},
        {"id": "Go", "steps": [{"type": "record", "file": "dir.csv", "columns": [{"name": "a"}], "onFail": "continue"},
                               {"type": "log", "message": "接着走"}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Bad", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "Go", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走"));

    // 写错的配置
    Step step;
    QString error;
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "record", "columns": [{"name": "a"}]})").object(), step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "record", "file": "a.csv", "columns": []})").object(), step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "record", "file": "a.csv", "columns": [{"value": "x"}]})").object(), step, "x", &error));
}

// 运行程序：输出、退出码存进变量；退出码不是 0、起不来、超时算失败。用 cmake -E(打包机上都有 cmake)
void TestAutomation::runProgramStep()
{
    const QString cmake = QStandardPaths::findExecutable(QStringLiteral("cmake"));
    if (cmake.isEmpty())
        QSKIP("找不到 cmake");
    FlowRunner runner;
    runner.setVariables(Variables{{"SN", "HS001"}, {"CMAKE", cmake}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Ok", "steps": [
            {"type": "run", "program": "${CMAKE}", "arguments": ["-E", "echo", "sn=${SN}"], "saveAs": "OUT", "codeAs": "CODE"},
            {"type": "log", "message": "输出 ${OUT} 退出码 ${CODE}"}]},
        {"id": "Bad", "steps": [{"type": "run", "program": "${CMAKE}", "arguments": ["-E", "false"], "codeAs": "CODE"}]},
        {"id": "Go", "steps": [
            {"type": "run", "program": "${CMAKE}", "arguments": ["-E", "false"], "codeAs": "CODE", "onFail": "continue"},
            {"type": "log", "message": "接着走 ${CODE}"}]},
        {"id": "Missing", "steps": [{"type": "run", "program": "/no/such/program-velix"}]},
        {"id": "Slow", "steps": [{"type": "run", "program": "${CMAKE}", "arguments": ["-E", "sleep", "5"], "timeoutMs": 300}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Ok", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("输出 sn=HS001 退出码 0"), qPrintable(log.join('|')));
    QCOMPARE(runFlow(runner, "Bad", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('|').contains("退出码"));
    QCOMPARE(runFlow(runner, "Go", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走 1"));
    QCOMPARE(runFlow(runner, "Missing", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('|').contains("起不来"));
    QElapsedTimer clock;
    clock.start();
    QCOMPARE(runFlow(runner, "Slow", &log), FlowRunner::Result::Failed);
    QVERIFY(clock.elapsed() < 3000);  // 超时就停掉，不等它睡满 5 秒
    QVERIFY(log.join('|').contains("已停止"));

    // 停止流程时程序跟着停
    runner.setFlows(makeFlows(R"json([{"id": "S", "steps": [{"type": "run", "program": "${CMAKE}", "arguments": ["-E", "sleep", "5"]}]}])json"));
    QVERIFY(runner.start("S"));
    QTest::qWait(100);
    clock.restart();
    runner.stop();
    QVERIFY(!runner.isRunning());
    QVERIFY(clock.elapsed() < 2000);
}

// HTTP 请求：在测试里起一个只会回固定内容的小服务器
void TestAutomation::httpStep()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QByteArray lastRequest;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        QTcpSocket *socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&lastRequest, socket] {
            lastRequest += socket->readAll();
            const qsizetype end = lastRequest.indexOf("\r\n\r\n");
            if (end < 0)
                return;
            const QByteArray head = lastRequest.left(end);
            qsizetype length = 0;
            for (const QByteArray &line : head.split('\n'))
                if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
            if (lastRequest.size() < end + 4 + length)
                return;
            if (head.contains("/slow"))
                return;  // 一直不回
            const bool missing = head.contains("/missing");
            const QByteArray body = missing ? QByteArray("not found") : QByteArray("{\"ok\":true}");
            socket->write((missing ? "HTTP/1.1 404 Not Found\r\n" : "HTTP/1.1 200 OK\r\n") + QByteArray("Content-Length: ")
                          + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());

    FlowRunner runner;
    runner.setVariables(Variables{{"SN", "HS001"}, {"BASE", base}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Post", "steps": [
            {"type": "http", "method": "POST", "url": "${BASE}/result",
             "body": "sn=${SN}", "headers": {"Content-Type": "text/plain", "X-Line": "A3"}, "saveAs": "RESP", "codeAs": "STATUS"},
            {"type": "log", "message": "${STATUS} ${RESP}"}]},
        {"id": "Missing", "steps": [{"type": "http", "url": "${BASE}/missing", "codeAs": "STATUS"}]},
        {"id": "Slow", "steps": [{"type": "http", "url": "${BASE}/slow", "timeoutMs": 300}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Post", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("200 {\"ok\":true}"), qPrintable(log.join('|')));
    QVERIFY(lastRequest.startsWith("POST /result"));
    QVERIFY(lastRequest.contains("X-Line: A3"));
    QVERIFY(lastRequest.endsWith("sn=HS001"));
    lastRequest.clear();
    QCOMPARE(runFlow(runner, "Missing", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('|').contains("404"));
    lastRequest.clear();
    QCOMPARE(runFlow(runner, "Slow", &log), FlowRunner::Result::Failed);

    // 写错的配置
    Step step;
    QString error;
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "http"})").object(), step, "x", &error));
    // 不用原始字符串写网址：moc 不认原始字符串，里面的 // 会被它当成注释
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "http"}, {"url", "http" "://a"}, {"method", "FETCH"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "run"})").object(), step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonDocument::fromJson(R"({"type": "run", "program": "a", "saveAs": "1x"})").object(), step, "x", &error));
}

// 运行脚本：vars 读写变量、line 是最近等到的一行、log 写日志、return false 失败；代码里的 ${} 不当变量换
void TestAutomation::scriptStep()
{
    FlowRunner runner;
    runner.setVariables(Variables{{"SN", "007"}, {"N", "2"}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Parse", "steps": [
            {"type": "send", "data": "ver"},
            {"type": "wait", "match": "VER", "timeoutMs": 500},
            {"type": "script", "code": "const m = line.match(/VER (\\S+) build (\\d+)/);\nif (!m) return false;\nvars.VERSION = m[1];\nvars.BUILD = Number(m[2]) + vars.N;\nlog('版本', vars.VERSION, `共 ${vars.N} 项`);\nreturn vars.BUILD * 2;", "saveAs": "DOUBLE"},
            {"type": "log", "message": "${VERSION} ${BUILD} ${DOUBLE} ${SN}"}]},
        {"id": "Fail", "steps": [{"type": "script", "code": "return false;"}]},
        {"id": "Throw", "steps": [{"type": "script", "code": "nope();"}]},
        {"id": "Loop", "steps": [{"type": "script", "code": "while (true) {}", "onFail": "continue"},
                                 {"type": "log", "message": "接着走"}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("ver\r\n", {"VER 1.2.3 build 45"});
    QStringList log;
    QCOMPARE(runFlow(runner, "Parse", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("1.2.3 47 94 007"), qPrintable(log.join('|')));  // SN 没动过：还是 007，不变成 7
    QVERIFY(log.contains("脚本：版本 1.2.3 共 2 项"));                     // 模板字符串里的 ${} 是 JS 自己的
    QCOMPARE(runFlow(runner, "Fail", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('|').contains("false"));
    QCOMPARE(runFlow(runner, "Throw", &log), FlowRunner::Result::Failed);
    QVERIFY(log.join('|').contains("脚本出错"));
    QCOMPARE(runFlow(runner, "Loop", &log), FlowRunner::Result::Success);  // 死循环被看门狗打断，按配置接着走
    QVERIFY(log.contains("接着走"));

    // 配置里：脚本改的变量算运行中的变量(后面的步骤能用，不算没定义)；代码里的 ${x} 不当变量查
    AutomationStore store;
    QStringList errors;
    const QJsonObject config = QJsonDocument::fromJson(R"json({"flows": [{"id": "F", "steps": [
        {"type": "script", "code": "vars.RESULT = 'ok'; vars.COUNT += 1; log(`${vars.RESULT}`);"},
        {"type": "log", "message": "${RESULT} ${COUNT}"}]}]})json").object();
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.flows().first().steps.front().code, QString("vars.RESULT = 'ok'; vars.COUNT += 1; log(`${vars.RESULT}`);"));
}

// 运行前查要传的文件：文件区里没有、电脑上找不到；子流程里的也查；运行中才有值的不查
void TestAutomation::transferProblemsBeforeRun()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile real(dir.filePath("fw.bin"));
    QVERIFY(real.open(QIODevice::WriteOnly));
    real.write("x");
    real.close();

    AutomationStore store;
    QStringList errors;
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "variables": {"FLASH": "7583", "EE": "de14"},
        "flows": [
            {"id": "Main", "steps": [
                {"type": "transfer", "id": "传 Flash", "file": "${FLASH}", "fileBy": "tag"},
                {"type": "set", "name": "PICK", "value": "x"},
                {"type": "transfer", "file": "${PICK}"},
                {"type": "call", "flow": "Sub"}]},
            {"id": "Sub", "steps": [{"type": "if", "condition": {"op": "exists"},
                                     "then": [{"type": "transfer", "file": "${EE}", "fileBy": "tag"}]}]}]})json").object();
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));

    FileStore files;
    QStringList problems = transferProblems(store.runtimeFlows(), "Main", files);
    QCOMPARE(problems.size(), 2);  // 7583、de14 都没有；${PICK} 运行中才有值，不查
    QVERIFY(problems.at(0).startsWith("传 Flash："));
    QVERIFY(problems.at(1).contains("de14"));

    FileEntry flash;
    flash.name = "主控";
    flash.tags = {"7583"};
    flash.path = dir.filePath("fw.bin");
    files.add(flash);
    FileEntry ee;
    ee.name = "EEPROM";
    ee.tags = {"de14"};
    ee.path = "D:/桌面/eeprom.bin";  // 别的电脑上的路径
    files.add(ee);
    problems = transferProblems(store.runtimeFlows(), "Main", files);
    QCOMPARE(problems.size(), 1);
    QVERIFY(problems.first().contains("本机不存在文件「EEPROM」"));

    ee.path = dir.filePath("fw.bin");
    files.update(1, ee);
    QVERIFY(transferProblems(store.runtimeFlows(), "Main", files).isEmpty());
    // 变量的值写错了：也查得出来
    QVERIFY(store.setVariableValues({{"FLASH", "7584"}}));
    QCOMPARE(transferProblems(store.runtimeFlows(), "Main", files).size(), 1);

    // 共享变量("static": true)在 runtimeFlows 中保留 ${...}，传入当前变量表后同样查得出来；
    // 既是 "static": true 又被 set/saveAs 写入的变量仍在运行期定值，不误报。
    AutomationStore sharedStore;
    const QJsonObject sharedConfig = QJsonDocument::fromJson(R"json({
        "variables": {
            "SHARED_FLASH": {"static": true, "value": "missing_tag"},
            "SHARED_PICK": {"static": true, "value": "missing_pick"}
        },
        "flows": [
            {"id": "Main", "steps": [
                {"type": "transfer", "id": "传共享 Flash", "file": "${SHARED_FLASH}", "fileBy": "tag"},
                {"type": "set", "name": "SHARED_PICK", "value": "x"},
                {"type": "transfer", "file": "${SHARED_PICK}", "fileBy": "tag"}]}]})json").object();
    QVERIFY2(sharedStore.load(sharedConfig, nullptr, &errors), qPrintable(errors.join('\n')));

    QCOMPARE(transferProblems(sharedStore.runtimeFlows(), "Main", files, sharedStore.variables()).size(), 1);
    QVERIFY(transferProblems(sharedStore.runtimeFlows(), "Main", files, sharedStore.variables())
                .first()
                .startsWith(QStringLiteral("传共享 Flash：")));

    QVERIFY(sharedStore.setSharedValue(QStringLiteral("SHARED_FLASH"), QStringLiteral("7583")));
    QVERIFY(transferProblems(sharedStore.runtimeFlows(), "Main", files, sharedStore.variables()).isEmpty());

    QVERIFY(sharedStore.setSharedValue(QStringLiteral("SHARED_FLASH"), QString()));
    const QStringList emptyProblems =
        transferProblems(sharedStore.runtimeFlows(), "Main", files, sharedStore.variables());
    QCOMPARE(emptyProblems.size(), 1);
    QVERIFY(emptyProblems.first().contains(QStringLiteral("文件名为空")));
}

void TestAutomation::storeRuntimeVariables()
{
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "variables": {"MODE": "A", "FIXED": "x"},
        "flows": [{"id": "F", "steps": [
            {"type": "log", "message": "before ${MODE} ${FIXED}"},
            {"type": "set", "name": "MODE", "value": "B"},
            {"type": "set", "name": "LOCAL", "value": "${MODE}${FIXED}"},
            {"type": "log", "message": "after ${MODE} ${LOCAL}"}]}]})json").object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    for (int run = 0; run < 2; ++run) {
        QStringList log;
        QCOMPARE(runFlow(runner, "F", &log), FlowRunner::Result::Success);
        QVERIFY2(log.contains("before A x"), qPrintable(log.join('|')));
        QVERIFY(log.contains("after B Bx"));
    }

    // 没定义也没人 set 的变量照样报错
    AutomationStore bad;
    const QJsonObject undefinedVariable = QJsonDocument::fromJson(R"({"flows": [{"id": "F", "steps": [
        {"type": "log", "message": "${NOPE}"}]}]})").object();
    QVERIFY(!bad.load(undefinedVariable, nullptr, &errors));
    QVERIFY(errors.join('\n').contains("NOPE"));
}

// 提示：不等的接着走；等的停在那里，点「继续」往下走，点「停止」按取消结束
void TestAutomation::flowNotify()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Tell", "steps": [{"type": "notify", "message": "看一下"}, {"type": "log", "message": "接着走"}]},
        {"id": "Ask", "steps": [{"type": "notify", "message": "插上板子", "wait": true},
                                {"type": "log", "message": "用户点了继续"}]}])json"));
    QSignalSpy notified(&runner, &FlowRunner::notifyRequested);
    QStringList log;
    QCOMPARE(runFlow(runner, "Tell", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走"));
    QCOMPARE(notified.size(), 1);
    QCOMPARE(notified.at(0).at(1).toBool(), false);

    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Ask"));
    QVERIFY(runner.isRunning());  // 停在提示这一步
    QCOMPARE(notified.last().at(1).toBool(), true);
    QTest::qWait(50);
    QVERIFY(runner.isRunning());
    runner.notifyAnswered(true);
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);

    QVERIFY(runner.start("Ask"));
    runner.notifyAnswered(false);
    QCOMPARE(finished.size(), 2);
    QCOMPARE(finished.at(1).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);
}

// goto 跳回去、中间没有等待：执行上限一到就停，不把界面卡死
void TestAutomation::flowEndlessLoopStops()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Spin", "steps": [{"type": "log", "id": "top", "message": "转"}, {"type": "goto", "target": "top"}]},
        {"id": "Empty", "steps": [{"type": "repeat", "until": {"condition": {"op": "contains", "expected": "x"}}, "steps": []}]}])json"));
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Spin"));
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Failed);
    QVERIFY(finished.at(0).at(1).toString().contains("死循环"));
    QVERIFY(!runner.isRunning());

    QVERIFY(runner.start("Empty"));
    QCOMPARE(finished.size(), 2);
    QCOMPARE(finished.at(1).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Failed);
}

// 收尾：失败、超时、被停止、死循环保护停下时执行，成功时不执行；子流程从里往外各自执行；
// 收尾本身失败不改变结果；收尾执行中再停止就立即结束
void TestAutomation::flowCleanupRunsOnFailureAndStop()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Fail", "steps": [{"type": "send", "data": "RUN"}, {"type": "return", "result": "fail", "message": "电流过大"}],
         "cleanup": [{"type": "send", "data": "STOP"}]},
        {"id": "Ok", "steps": [{"type": "send", "data": "RUN"}], "cleanup": [{"type": "send", "data": "STOP"}]},
        {"id": "Hang", "steps": [{"type": "send", "data": "RUN"}, {"type": "wait", "match": "never", "timeoutMs": 60000}],
         "cleanup": [{"type": "send", "data": "STOP"}]},
        {"id": "SlowCleanup", "steps": [{"type": "wait", "match": "never", "timeoutMs": 60000}],
         "cleanup": [{"type": "delay", "ms": 60000}, {"type": "send", "data": "STOP"}]},
        {"id": "Child", "steps": [{"type": "return", "result": "fail", "message": "子流程出错"}],
         "cleanup": [{"type": "send", "data": "CHILD_STOP"}]},
        {"id": "Parent", "steps": [{"type": "call", "flow": "Child"}, {"type": "send", "data": "NEVER"}],
         "cleanup": [{"type": "send", "data": "PARENT_STOP"}]},
        {"id": "BadCleanup", "steps": [{"type": "return", "result": "fail", "message": "原因"}],
         "cleanup": [{"type": "return", "result": "fail", "message": "收尾也出错"}]},
        {"id": "Spin", "steps": [{"type": "log", "id": "top", "message": "转"}, {"type": "goto", "target": "top"}],
         "cleanup": [{"type": "send", "data": "STOP"}]}])json"));
    FakeDevice device(runner);
    auto sentText = [&device] {
        QStringList out;
        for (const QByteArray &data : std::as_const(device.received))
            out.append(QString::fromUtf8(data).trimmed());
        return out;
    };

    QStringList log;
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QCOMPARE(runFlow(runner, "Fail", &log), FlowRunner::Result::Failed);
    QCOMPARE(sentText(), QStringList({"RUN", "STOP"}));
    QCOMPARE(finished.last().at(1).toString(), QStringLiteral("电流过大"));  // 结果和原因不变
    QCOMPARE(runner.lastFailedStep(), 1);  // 停在正常步骤的第 2 步，不是收尾里的
    QVERIFY(log.join('\n').contains(QStringLiteral("执行收尾步骤")));

    device.received.clear();
    QCOMPARE(runFlow(runner, "Ok"), FlowRunner::Result::Success);
    QCOMPARE(sentText(), QStringList({"RUN"}));  // 成功时不执行

    // 停止：先执行收尾再结束
    device.received.clear();
    QVERIFY(runner.start("Hang"));
    QTRY_COMPARE(sentText(), QStringList({"RUN"}));
    runner.stop();
    QVERIFY(!runner.isRunning());
    QCOMPARE(sentText(), QStringList({"RUN", "STOP"}));
    QCOMPARE(finished.last().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);

    // 收尾执行中再停止：立即结束，不等收尾
    device.received.clear();
    QVERIFY(runner.start("SlowCleanup"));
    runner.stop();
    QVERIFY(runner.isRunning());
    QVERIFY(runner.isCleaningUp());
    QVERIFY(runner.currentPath().contains(QStringLiteral("收尾")));
    runner.stop();
    QVERIFY(!runner.isRunning());
    QVERIFY(sentText().isEmpty());
    QCOMPARE(finished.last().at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);

    // 子流程失败：子流程的收尾先执行，再执行调用它的流程的收尾
    device.received.clear();
    QCOMPARE(runFlow(runner, "Parent"), FlowRunner::Result::Failed);
    QCOMPARE(sentText(), QStringList({"CHILD_STOP", "PARENT_STOP"}));

    // 收尾本身失败：记日志，结果仍是原来的
    log.clear();
    QCOMPARE(runFlow(runner, "BadCleanup", &log), FlowRunner::Result::Failed);
    QCOMPARE(finished.last().at(1).toString(), QStringLiteral("原因"));
    QVERIFY(log.join('\n').contains(QStringLiteral("收尾也出错")));

    // 死循环保护停下时也执行收尾
    device.received.clear();
    QCOMPARE(runFlow(runner, "Spin"), FlowRunner::Result::Failed);
    QCOMPARE(sentText(), QStringList({"STOP"}));
    QVERIFY(finished.last().at(1).toString().contains(QStringLiteral("死循环")));
}

void TestAutomation::flowCleanupCodeAndValidation()
{
    const QList<Flow> flows = makeFlows(R"json([{"id": "M", "steps": [{"type": "send", "data": "RUN"}],
        "cleanup": [{"type": "send", "data": "STOP"}, {"type": "log", "message": "已停机"}]}])json");
    const QString code = FlowCode::format(flows.first());
    QVERIFY2(code.contains(QStringLiteral("cleanup {")), qPrintable(code));
    Flow parsed;
    QString error;
    int line = 0;
    QVERIFY2(FlowCode::parse(code, &parsed, &error, &line), qPrintable(error + "\n" + code));
    QCOMPARE(parsed.toJson(), flows.first().toJson());

    const QString twice = QStringLiteral("flow X {\n    log \"a\"\n    cleanup {\n        log \"b\"\n    }\n    cleanup {\n        log \"c\"\n    }\n}\n");
    QVERIFY(!FlowCode::parse(twice, &parsed, &error, &line));
    const QString notLast = QStringLiteral("flow X {\n    cleanup {\n        log \"b\"\n    }\n    log \"a\"\n}\n");
    QVERIFY(!FlowCode::parse(notLast, &parsed, &error, &line));
    QVERIFY(error.contains(QStringLiteral("最后")));

    // 收尾里的 goto 只能跳到收尾里的步骤
    const QStringList problems = validateFlows(makeFlows(R"json([{"id": "G",
        "steps": [{"type": "log", "id": "main", "message": "x"}],
        "cleanup": [{"type": "goto", "target": "main"}]}])json"), nullptr);
    QVERIFY2(problems.join('\n').contains(QStringLiteral("main")), qPrintable(problems.join('\n')));
}

void TestAutomation::flowNewStepErrors()
{
    auto stepError = [](const char *json) {
        Step step;
        QString error;
        if (Step::fromJson(QJsonDocument::fromJson(json).object(), step, "这一步", &error))
            return QString();
        return error;
    };
    // {步骤 JSON, 出错信息里应该提到的字}。原始字符串不能直接写在 QVERIFY 里(moc 看不懂)，先放进表里
    const QList<QPair<const char *, const char *>> cases = {
        {R"({"type": "repeat", "steps": []})", "times"},
        {R"({"type": "repeat", "times": -1, "steps": []})", "times"},
        {R"({"type": "goto"})", "target"},
        {R"({"type": "set", "name": "1abc", "value": "x"})", "变量名"},
        {R"({"type": "wait", "match": "a", "onTimeout": "goto"})", "goto"},
        {R"({"type": "wait", "match": "a", "saveAs": "a-b"})", "saveAs"},
        {R"({"type": "notify"})", "message"},
        {R"({"type": "if", "variable": "x y", "condition": {"op": "exists"}})", "variable"},
    };
    for (const auto &item : cases) {
        const QString error = stepError(item.first);
        QVERIFY2(error.contains(QString::fromUtf8(item.second)), qPrintable(QString::fromUtf8(item.first) + " → " + error));
    }

    // JSON 读进来再写出去不变
    const QJsonObject repeat = QJsonDocument::fromJson(R"({"type": "repeat", "times": 5,
        "until": {"variable": "N", "extract": {"mode": "whole_line"}, "condition": {"op": "==", "expected": "3"}},
        "steps": [{"type": "set", "name": "N", "value": "3"}, {"type": "goto", "target": "x"},
                  {"type": "notify", "message": "m", "wait": true},
                  {"type": "wait", "match": "a", "onTimeout": "goto", "goto": "x", "saveAs": "S", "timeoutMs": 10}]})").object();
    Step step;
    QString error;
    QVERIFY2(Step::fromJson(repeat, step, "x", &error), qPrintable(error));
    Step again;
    QVERIFY(Step::fromJson(step.toJson(), again, "x", &error));
    QCOMPARE(again.toJson(), step.toJson());
    QCOMPARE(again.repeatSteps.size(), size_t(4));
    QCOMPARE(again.variable, QStringLiteral("N"));

    // goto 只能跳到同一层或外面几层：跳进别的分支里不行
    const QList<Flow> flows = makeFlows(R"json([{"id": "G", "steps": [
        {"type": "if", "condition": {"op": "exists"},
         "then": [{"type": "log", "id": "inside", "message": "a"}],
         "else": [{"type": "goto", "target": "inside"}]},
        {"type": "goto", "target": "nowhere"}]}])json");
    const QString problems = validateFlows(flows, nullptr).join('\n');
    QVERIFY2(problems.contains("inside") && problems.contains("nowhere"), qPrintable(problems));
    const QList<Flow> good = makeFlows(R"json([{"id": "G", "steps": [
        {"type": "log", "id": "top", "message": "a"},
        {"type": "repeat", "times": 2, "steps": [{"type": "if", "condition": {"op": "exists"},
            "then": [{"type": "goto", "target": "top"}]}]}]}])json");
    QVERIFY(validateFlows(good, nullptr).isEmpty());
}

void TestAutomation::stopAndSetFlowsDoNotDangleCurrentStep()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Old", "steps": [{"type": "wait", "id": "WaitOld", "match": "OK", "timeoutMs": 5000}]},
        {"id": "New", "steps": [{"type": "log", "id": "StepNew", "message": "hi"}]}
    ])json"));

    QString seenPathOnStart;
    connect(&runner, &FlowRunner::runningChanged, &runner, [&](bool running) {
        if (running)
            seenPathOnStart = runner.currentPath();
    });

    QVERIFY(runner.start(QStringLiteral("Old")));
    QVERIFY(runner.isRunning());
    // 运行中途替换流程(内部 stop + 清空旧 Flow)：不能保留指向已释放 Step 的 m_currentStep
    runner.setFlows(makeFlows(R"json([
        {"id": "Fresh", "steps": [{"type": "log", "id": "StepFresh", "message": "ok"}]}
    ])json"));
    QVERIFY(!runner.isRunning());
    QCOMPARE(runner.currentPath(), QString());

    seenPathOnStart.clear();
    QVERIFY(runner.start(QStringLiteral("Fresh")));
    QCOMPARE(seenPathOnStart, QStringLiteral("Fresh"));
}

void TestAutomation::calculateDoesNotPolluteGlobalEngine()
{
    FlowRunner runner;
    double temp = 25.0;
    runner.setChannelReader([&temp](const QString &name, qint64) -> std::optional<double> {
        return name == QStringLiteral("温度") ? std::optional<double>(temp) : std::nullopt;
    });
    runner.setFlows(makeFlows(R"json([
        {"id": "First", "steps": [
            {"type": "set", "name": "ch", "value": "99"},
            {"type": "set", "name": "LEAK", "value": "123", "calc": true},
            {"type": "log", "message": "${ch} ${LEAK}"}
        ]},
        {"id": "Second", "steps": [
            {"type": "set", "name": "T", "value": "ch(\"温度\") + 1", "calc": true},
            {"type": "log", "message": "${T}"}
        ]}
    ])json"));

    QCOMPARE(runFlow(runner, "First"), FlowRunner::Result::Success);

    // First 里叫 "ch" 的变量和 "LEAK" 不能覆盖全局 ch() 函数或残留到下一次运行
    QStringList log;
    QCOMPARE(runFlow(runner, "Second", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains(QStringLiteral("26")), qPrintable(log.join('\n')));

    // 换一组流程(没有 LEAK 变量)：旧全局不能留在 JS 引擎里
    runner.setFlows(makeFlows(R"json([
        {"id": "UseDeletedVar", "steps": [
            {"type": "set", "name": "BAD", "value": "LEAK + 1", "calc": true}
        ]}
    ])json"));
    QCOMPARE(runFlow(runner, "UseDeletedVar"), FlowRunner::Result::Failed);
}

void TestAutomation::ruleCountAndConsecutiveWhileBusy()
{
    RuleEngine engine;
    engine.setRules({makeRule(R"({"id": "cnt", "startFlow": "Go", "trigger": {"mode": "count", "n": 3},
        "extract": {"mode": "whole_line"}, "condition": {"op": "==", "expected": "ERR"}})")});
    QSignalSpy suppressed(&engine, &RuleEngine::suppressed);
    QSignalSpy triggered(&engine, &RuleEngine::triggered);

    engine.setBusy(true);
    engine.feedLine(QStringLiteral("ERR"));
    engine.feedLine(QStringLiteral("ERR"));
    // 前 2 次还没到达阈值 n=3，不应误报 suppressed
    QCOMPARE(suppressed.size(), 0);
    QCOMPARE(triggered.size(), 0);
    // 第 3 次到达阈值且 busy，触发被抑制
    engine.feedLine(QStringLiteral("ERR"));
    QCOMPARE(suppressed.size(), 1);
    QCOMPARE(triggered.size(), 0);

    // 空闲后下一次命中立刻达到第 3 次并触发
    engine.setBusy(false);
    engine.feedLine(QStringLiteral("ERR"));
    QCOMPARE(triggered.size(), 1);

    // 字节规则在 triggered 槽里 reset/setRules 不能崩溃
    RuleEngine byteEngine;
    byteEngine.setRules({makeRule(R"({"id": "b", "startFlow": "F", "source": "bytes", "bytes": "AA 55",
        "trigger": {"mode": "every"}})")});
    QSignalSpy byteTrig(&byteEngine, &RuleEngine::triggered);
    connect(&byteEngine, &RuleEngine::triggered, &byteEngine, [&byteEngine] {
        byteEngine.reset();
    });
    byteEngine.feedBytes(QByteArray::fromHex("AA55AA55AA55"));
    QCOMPARE(byteTrig.size(), 3);
}

void TestAutomation::scriptIncrementAndNaNNumberParsing()
{
    const auto steps = makeFlows(R"json([{"id": "S", "steps": [
        {"type": "script", "code": "vars.A++; vars.B--; ++vars.C; vars['D'] += 1;"}
    ]}])json").first().steps;
    const QStringList names = runtimeVariableNames(steps);
    QVERIFY(names.contains(QStringLiteral("A")));
    QVERIFY(names.contains(QStringLiteral("B")));
    QVERIFY(names.contains(QStringLiteral("C")));
    QVERIFY(names.contains(QStringLiteral("D")));

    QVERIFY(!parseNumber(QStringLiteral("NaN")).has_value());
    QVERIFY(!parseNumber(QStringLiteral("inf")).has_value());
    QVERIFY(!parseNumber(QStringLiteral("-Infinity")).has_value());
    QCOMPARE(parseNumber(QStringLiteral("0x1F")).value(), 31.0);
    QCOMPARE(parseNumber(QStringLiteral("12.5")).value(), 12.5);
}

void TestAutomation::byteWaitManyBackToBackMatchesWithoutRecursion()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([{"id": "Burst", "steps": [
        {"type": "repeat", "times": 300, "steps": [
            {"type": "wait", "bytes": "AA 55", "timeoutMs": 1000}
        ]}
    ]}])json"));
    QVERIFY(runner.start(QStringLiteral("Burst")));
    const QByteArray one = QByteArray::fromHex("AA55");
    runner.feedBytes(one.repeated(300));
    QVERIFY(!runner.isRunning());
}

void TestAutomation::flowParamsLocalsAndCallArgs()
{
    AutomationStore store;
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "variables": {
            "FLASH_TARGET": "7583",
            "EEPROM_TARGET": "de14",
            "CRC": {"value": "GLOBAL_KEEP", "static": true},
            "LABEL": {"value": "ASK_GLOBAL", "ask": true}
        },
        "flows": [
            {
                "id": "UpgradePart",
                "name": "升级分区",
                "params": ["LABEL", "CMD", {"name": "TARGET", "default": "0000"}],
                "locals": {"CRC": "init"},
                "steps": [
                    {"type": "wait", "extract": {"mode": "after_keyword", "keyword": "${LABEL}", "position": 1, "length": 4},
                     "condition": {"op": "exists"}, "saveAs": "CRC", "timeoutMs": 1000},
                    {"type": "if", "variable": "CRC", "extract": {"mode": "whole_line"},
                     "condition": {"op": "!=", "expected": "${TARGET}", "caseSensitive": false},
                     "then": [
                         {"type": "send", "data": "${CMD}", "lineEnding": ""},
                         {"type": "log", "message": "UPGRADE ${LABEL} ${CRC}->${TARGET}"}
                     ],
                     "else": [
                         {"type": "log", "message": "OK ${LABEL} ${CRC}"}
                     ]}
                ]
            },
            {
                "id": "Main",
                "name": "主流程",
                "locals": {"OUTER": "keepme"},
                "steps": [
                    {"type": "call", "flow": "UpgradePart",
                     "args": {"LABEL": "FLASH:", "CMD": "f", "TARGET": "${FLASH_TARGET}"}},
                    {"type": "call", "flow": "UpgradePart",
                     "args": {"LABEL": "EEPROM:", "CMD": "e", "TARGET": "${EEPROM_TARGET}"}},
                    {"type": "log", "message": "AFTER CRC=${CRC} OUTER=${OUTER}"}
                ]
            }
        ]
    })json").object();
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));

    // 子流程自己的参数 LABEL 不应触发全局 LABEL 的运行前询问
    QVERIFY(!store.askVariables(QStringLiteral("Main")).contains(QStringLiteral("LABEL")));

    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    runner.setKeptVariables(store.keptVariables());
    QStringList sent;
    QStringList logs;
    QSignalSpy keptSpy(&runner, &FlowRunner::keptVariableChanged);
    connect(&runner, &FlowRunner::sendRequested, &runner, [&](const QByteArray &data) {
        sent.append(QString::fromUtf8(data));
    });
    connect(&runner, &FlowRunner::logMessage, &runner, [&](const QString &msg) {
        logs.append(msg);
    });
    QSignalSpy finished(&runner, &FlowRunner::finished);

    QVERIFY(runner.start(QStringLiteral("Main")));
    runner.feedLine(QStringLiteral("FLASH:1111"));   // 不匹配 7583 -> 发 "f"
    runner.feedLine(QStringLiteral("EEPROM:DE14"));  // 忽略大小写匹配 de14 -> 不发 "e"
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);
    QCOMPARE(sent, (QStringList{"f"}));
    QVERIFY(logs.contains(QStringLiteral("UPGRADE FLASH: 1111->7583")));
    QVERIFY(logs.contains(QStringLiteral("OK EEPROM: DE14")));
    // 离开子流程后外层同名全局变量 CRC 应被恢复，且子流程的局部变量 CRC 不会改写全局共享变量
    QVERIFY(logs.contains(QStringLiteral("AFTER CRC=GLOBAL_KEEP OUTER=keepme")));
    QCOMPARE(keptSpy.size(), 0);

    // 校验：传入未声明参数应报错
    QJsonObject badConfig = config;
    QJsonArray flows = badConfig.value("flows").toArray();
    QJsonObject mainObj = flows.at(1).toObject();
    QJsonArray mainSteps = mainObj.value("steps").toArray();
    QJsonObject callObj = mainSteps.at(0).toObject();
    callObj.insert("args", QJsonObject{{"TYPO", "x"}});
    mainSteps.replace(0, callObj);
    mainObj.insert("steps", mainSteps);
    flows.replace(1, mainObj);
    badConfig.insert("flows", flows);
    QVERIFY(!store.load(badConfig, nullptr, &errors));
    QVERIFY2(errors.join('\n').contains(QStringLiteral("TYPO")), qPrintable(errors.join('\n')));
}

void TestAutomation::flowCodeRoundTripAllSteps()
{
    const QJsonObject raw = QJsonDocument::fromJson(R"json({
        "id": "FullDemo",
        "name": "全步骤示例",
        "params": ["CMD", {"name": "TARGET", "default": "7583"}],
        "locals": {"NEED_MENU": "0", "CRC": ""},
        "steps": [
            {"type": "set", "name": "NEED_MENU", "value": "0"},
            {"type": "set", "name": "NEED_MENU", "value": "NEED_MENU + 1", "calc": true},
            {"type": "send", "command": "cmd-1"},
            {"type": "send", "data": "f", "lineEnding": ""},
            {"type": "send", "data": "AA 55", "format": "hex"},
            {"type": "channelSend", "action": "start", "profile": "p1"},
            {"type": "delay", "ms": 250},
            {"id": "等 Flash CRC", "type": "wait",
             "extract": {"mode": "after_keyword", "keyword": "INV Flash CRC", "position": 8, "length": 4, "caseSensitive": false},
             "condition": {"op": "exists"}, "saveAs": "CRC", "timeoutMs": 2000, "retries": 2, "resend": true,
             "onTimeout": "continue"},
            {"type": "wait", "bytes": "79 | 1F", "saveAs": "ACK", "timeoutMs": 1500, "onTimeout": "goto", "goto": "等 Flash CRC"},
            {"type": "if", "variable": "CRC", "extract": {"mode": "whole_line"},
             "condition": {"op": "!=", "expected": "${TARGET}", "caseSensitive": false, "compare": "text"},
             "then": [
                 {"type": "log", "message": "Flash CRC=${CRC}", "level": "warning"},
                 {"type": "transfer", "file": "${TARGET}", "fileBy": "tag",
                  "transfer": {"protocol": "xmodem1k", "handshakeTimeoutMs": 30000}, "onFail": "continue"},
                 {"type": "call", "flow": "SubFlow", "args": {"A": "1", "B": "${TARGET}"}, "onFail": "continue"}
             ],
             "else": [
                 {"type": "sound", "sound": "done", "durationMs": 1500},
                 {"type": "notify", "message": "继续", "wait": true}
             ]},
            {"type": "repeat", "times": 3,
             "until": {"extract": {"mode": "channel", "channel": "温度"}, "condition": {"op": ">=", "expected": "80", "compare": "number"}},
             "steps": [
                 {"type": "record", "file": "log.csv", "columns": [{"name": "SN", "value": "${CRC}"}], "time": false, "onFail": "continue"},
                 {"type": "run", "program": "python3", "arguments": ["check.py", "${CRC}"], "timeoutMs": 5000, "saveAs": "OUT", "codeAs": "RC", "onFail": "continue"},
                 {"type": "http", "method": "POST", "url": "http://127.0.0.1/api", "headers": {"X-Key": "1"}, "body": "{\"a\":1}", "timeoutMs": 3000, "saveAs": "RESP", "codeAs": "CODE"},
                 {"type": "script", "code": "const m = line.match(/(\\d+)/);\nif (!m) return false;\nvars.CRC = m[1];", "saveAs": "S_OUT", "onFail": "continue"},
                 {"type": "extension", "step": "acme.readReg", "args": {"address": "${CRC}", "mode": "RTU"}, "saveAs": "REG", "onFail": "continue"},
                 {"type": "goto", "target": "等 Flash CRC"}
             ]},
            {"type": "repeat", "forEach": {"folder": "固件/主控", "filter": "*.bin;*.hex", "recursive": true}, "steps": [
                 {"type": "file", "file": "${F}", "remove": ["旧"], "removePrefix": "CRC:", "add": ["CRC:${F_SIZE}", "已校验"],
                  "onConflict": "move", "onFail": "continue"}
             ]},
            {"type": "repeat", "forEach": {"dir": "${DIR}", "as": "G"}, "steps": [
                 {"type": "file", "file": "${G_PATH}", "add": ["x"], "onConflict": "skip"}
             ]},
            {"type": "checksum", "file": "${TARGET}", "fileBy": "tag", "model": "CRC-16/MODBUS",
             "output": {"base": "hex", "order": "little", "prefix": true, "uppercase": false},
             "expect": "${CRC}", "saveAs": "SUM", "sizeAs": "SIZE", "onFail": "continue"},
            {"type": "checksum", "path": "${DIR}/fw.bin", "spec": {"width": 12, "poly": "0x80F", "init": "0x0",
             "xorOut": "0xFFF", "refIn": true, "refOut": false}, "range": {"start": 4, "excludeTail": 2}, "sizeAs": "SIZE"},
            {"type": "checksum", "hex": "AA 55 ${CMD}", "output": {"base": "dec"}},
            {"type": "checksum", "text": "${SN}", "model": "CRC-8", "output": {"base": "bin"}, "saveAs": "SUM"},
            {"type": "return", "result": "success", "message": "完成"}
        ]
    })json").object();

    Flow original;
    QString err;
    QVERIFY2(Flow::fromJson(raw, original, &err), qPrintable(err));

    const QString code = FlowCode::format(original);
    Flow parsed;
    int errLine = 0;
    QVERIFY2(FlowCode::parse(code, &parsed, &err, &errLine), qPrintable(QStringLiteral("%1\n---\n%2").arg(err, code)));
    QCOMPARE(parsed.toJson(), original.toJson());

    // 带注释与错误行号提示
    Flow bad;
    QVERIFY(!FlowCode::parse(QStringLiteral("flow Bad {\n    // 注释\n    unknown_cmd \"x\"\n}\n"), &bad, &err, &errLine));
    QCOMPARE(errLine, 3);
    QVERIFY(err.contains(QStringLiteral("第 3 行")));
}

void TestAutomation::exprConditionsWhileBreakContinueAndReturnValue()
{
    const QString helperCode = QStringLiteral(
        "flow ReadVal \"读值\" (TAG) {\n"
        "    local V\n"
        "    V = wait after(\"${TAG}\", 1, 4) exists timeout 1000ms\n"
        "    return ok value \"${V}\"\n"
        "}\n");
    const QString mainCode = QStringLiteral(
        "flow Main \"主流程\" {\n"
        "    local RETRY = \"0\"\n"
        "    local LINE\n"
        "    local CRC\n"
        "\n"
        "    CRC = call ReadVal(TAG=\"CRC:\")\n"
        "    while expr(RETRY < 3) max 10 {\n"
        "        LINE = wait expr(line.includes(\"OK\") || line.includes(\"ERR\")) timeout 1000ms\n"
        "        if expr(LINE.includes(\"OK\") && String(CRC).toLowerCase() == \"7583\") {\n"
        "            log \"DONE ${CRC} retry=${RETRY}\"\n"
        "            break\n"
        "        } else if expr(LINE.includes(\"ERR\")) {\n"
        "            RETRY = calc \"RETRY + 1\"\n"
        "            log \"RETRY ${RETRY}\"\n"
        "            continue\n"
        "        } else {\n"
        "            log \"UNEXPECTED\"\n"
        "        }\n"
        "        log \"SHOULD_SKIP\"\n"
        "    }\n"
        "    return ok \"ALL_OK\" value \"${CRC}\"\n"
        "}\n");

    Flow helperFlow, mainFlow;
    QString err;
    int errLine = 0;
    QVERIFY2(FlowCode::parse(helperCode, &helperFlow, &err, &errLine), qPrintable(err));
    QVERIFY2(FlowCode::parse(mainCode, &mainFlow, &err, &errLine), qPrintable(err));

    // 1:1 代码视图无损往返（含 expr、else if、while max、break、continue、call saveAs、return value）
    const QString formattedMain = FlowCode::format(mainFlow);
    QVERIFY(formattedMain.contains(QStringLiteral("} else if expr(")));
    QVERIFY(formattedMain.contains(QStringLiteral("while expr(RETRY < 3) max 10 {")));
    QVERIFY(formattedMain.contains(QStringLiteral("CRC = call ReadVal(TAG=\"CRC:\")")));
    Flow reparsedMain;
    QVERIFY2(FlowCode::parse(formattedMain, &reparsedMain, &err, &errLine), qPrintable(err));
    QCOMPARE(reparsedMain.toJson(), mainFlow.toJson());

    // 运行端到端验证
    const QJsonObject cfg{{"flows", QJsonArray{helperFlow.toJson(), mainFlow.toJson()}}};
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(cfg, nullptr, &errors), qPrintable(errors.join('\n')));

    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    QStringList logs;
    connect(&runner, &FlowRunner::logMessage, &runner, [&](const QString &msg) { logs.append(msg); });
    QSignalSpy finished(&runner, &FlowRunner::finished);

    QVERIFY(runner.start(QStringLiteral("Main")));
    runner.feedLine(QStringLiteral("CRC:7583"));
    runner.feedLine(QStringLiteral("BUSY"));       // 不匹配 wait expr，应被忽略
    runner.feedLine(QStringLiteral("ERR: retry")); // 命中 else if -> RETRY=1 -> continue（跳过 SHOULD_SKIP）
    runner.feedLine(QStringLiteral("OK: ready"));  // 命中 if -> break -> 结束流程
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Success);
    QCOMPARE(finished.at(0).at(1).toString(), QStringLiteral("ALL_OK"));
    QVERIFY(logs.contains(QStringLiteral("RETRY 1")));
    QVERIFY(logs.contains(QStringLiteral("DONE 7583 retry=1")));
    QVERIFY(!logs.contains(QStringLiteral("SHOULD_SKIP")));

    // 校验：循环外使用 break / continue 必须报错
    Flow badLoop;
    QVERIFY2(FlowCode::parse(QStringLiteral("flow BadLoop {\n    break\n}\n"), &badLoop, &err, &errLine), qPrintable(err));
    const QStringList badProblems = validateFlows({badLoop}, nullptr);
    QVERIFY(!badProblems.isEmpty());
}

// 局部变量按声明顺序初始化：后面的初值引用前面的，存成 JSON 再读回来顺序不变
void TestAutomation::localsKeepDeclarationOrder()
{
    Flow flow;
    flow.id = QStringLiteral("Main");
    flow.locals = {{QStringLiteral("Z"), QStringLiteral("1")}, {QStringLiteral("A"), QStringLiteral("${Z}")},
                   {QStringLiteral("M"), QString()}};
    Step log;
    log.type = Step::Type::Log;
    log.message = QStringLiteral("A=${A}");
    flow.steps.push_back(log);

    Flow back;
    QString error;
    QVERIFY2(Flow::fromJson(flow.toJson(), back, &error), qPrintable(error));
    QCOMPARE(back.locals, flow.locals);

    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(QJsonObject{{"flows", QJsonArray{flow.toJson()}}}, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    QStringList logs;
    connect(&runner, &FlowRunner::logMessage, &runner, [&](const QString &message) { logs.append(message); });
    QVERIFY(runner.start(QStringLiteral("Main")));
    QVERIFY2(logs.contains(QStringLiteral("A=1")), qPrintable(logs.join('\n')));
}

// call 的 saveAs 只接收 return 写的返回值：只有提示文字、或者没有 return 时，变量保持原值
void TestAutomation::callSaveAsTakesOnlyReturnValue()
{
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "flows": [
            {"id": "Main", "steps": [
                {"type": "set", "name": "R", "value": "old"},
                {"type": "call", "flow": "MessageOnly", "saveAs": "R"},
                {"type": "log", "message": "A=${R}"},
                {"type": "call", "flow": "NoReturn", "saveAs": "R"},
                {"type": "log", "message": "B=${R}"},
                {"type": "call", "flow": "WithValue", "saveAs": "R"},
                {"type": "log", "message": "C=${R}"}]},
            {"id": "MessageOnly", "steps": [{"type": "return", "result": "success", "message": "done"}]},
            {"id": "NoReturn", "steps": [{"type": "delay", "ms": 0}]},
            {"id": "WithValue", "steps": [{"type": "return", "result": "success", "value": "42"}]}]})json").object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    QStringList logs;
    connect(&runner, &FlowRunner::logMessage, &runner, [&](const QString &message) { logs.append(message); });
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start(QStringLiteral("Main")));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY2(logs.contains(QStringLiteral("A=old")), qPrintable(logs.join('\n')));
    QVERIFY(logs.contains(QStringLiteral("B=old")));
    QVERIFY(logs.contains(QStringLiteral("C=42")));
}

// 表达式条件只按文本行求值：跟「通道数值」取值写在一起时读配置就报错，不悄悄忽略表达式
void TestAutomation::exprRejectsChannelExtract()
{
    Step step;
    QString error;
    const QJsonObject wait{{"type", "wait"}, {"expr", "T > 80"}, {"timeoutMs", 1000},
                           {"extract", QJsonObject{{"mode", "channel"}, {"channel", "T"}}}};
    QVERIFY(!Step::fromJson(wait, step, QStringLiteral("测试"), &error));
    QVERIFY2(error.contains("ch("), qPrintable(error));
    // 按文本取值可以跟表达式一起写(等到后 saveAs 存取出的部分)
    const QJsonObject textWait{{"type", "wait"}, {"expr", "line.includes(\"OK\")"}, {"timeoutMs", 1000},
                               {"extract", QJsonObject{{"mode", "after_keyword"}, {"keyword", "OK"}}}};
    QVERIFY2(Step::fromJson(textWait, step, QStringLiteral("测试"), &error), qPrintable(error));
}

// 共享变量被子流程的同名局部变量遮住时，控件改的值不影响子流程里的局部变量，
// 子流程结束、外层恢复后用的是新值，而不是进入子流程前的旧值
void TestAutomation::sharedValueWhileShadowedByLocal()
{
    const QJsonObject config = QJsonDocument::fromJson(R"json({
        "variables": {"SPEED": {"value": "1", "keep": true}},
        "flows": [
            {"id": "Main", "steps": [
                {"type": "call", "flow": "Sub"},
                {"type": "log", "message": "outer=${SPEED}"}]},
            {"id": "Sub", "locals": [{"name": "SPEED", "value": "local"}], "steps": [
                {"type": "wait", "match": "GO", "timeoutMs": 5000},
                {"type": "log", "message": "inner=${SPEED}"}]}]})json").object();
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowRunner runner;
    runner.setFlows(store.runtimeFlows());
    runner.setVariables(store.variables());
    runner.setKeptVariables(store.keptVariables());
    QStringList logs;
    connect(&runner, &FlowRunner::logMessage, &runner, [&](const QString &message) { logs.append(message); });
    QVERIFY(runner.start(QStringLiteral("Main")));
    runner.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("9"));  // 控件在子流程等待期间改了值
    runner.feedLine(QStringLiteral("GO"));
    QVERIFY2(logs.contains(QStringLiteral("inner=local")), qPrintable(logs.join('\n')));
    QVERIFY2(logs.contains(QStringLiteral("outer=9")), qPrintable(logs.join('\n')));
}

// 计算校验：十六进制 / 文本 / 电脑上的文件 / 文件区文件，存变量、核对期望值、停止时取消
void TestAutomation::checksumStep()
{
    QTemporaryDir dir;
    QFile file(dir.filePath("fw.bin"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("123456789");
    file.close();

    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("固件");
    entry.tags = {QStringLiteral("0x1234")};
    entry.path = file.fileName();
    files.add(entry);

    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setVariables(Variables{{"DIR", dir.path()}, {"CMD", "31 32 33"}, {"SN", "123456789"},
                                  {"GOOD", "CBF43926"}, {"BAD", "0x12345678"}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Hex", "steps": [
            {"type": "checksum", "hex": "${CMD} 34 35 36 37 38 39", "model": "CRC-16/MODBUS", "saveAs": "BIG", "sizeAs": "N"},
            {"type": "checksum", "hex": "${CMD} 34 35 36 37 38 39", "model": "crc16 modbus",
             "output": {"order": "little", "prefix": true}, "saveAs": "LITTLE"},
            {"type": "log", "message": "${BIG} ${LITTLE} ${N}"}]},
        {"id": "Text", "steps": [
            {"type": "checksum", "text": "${SN}", "saveAs": "CRC", "expect": "${GOOD}"},
            {"type": "log", "message": "text ${CRC}"}]},
        {"id": "Path", "steps": [
            {"type": "checksum", "path": "${DIR}/fw.bin", "saveAs": "CRC", "sizeAs": "SIZE", "expect": "cbf43926"},
            {"type": "log", "message": "path ${CRC} ${SIZE}"}]},
        {"id": "Range", "steps": [
            {"type": "checksum", "path": "${DIR}/fw.bin", "range": {"start": 1, "excludeTail": 2}, "sizeAs": "SIZE"},
            {"type": "log", "message": "range ${SIZE}"}]},
        {"id": "Area", "steps": [
            {"type": "checksum", "file": "0x1234", "fileBy": "tag", "saveAs": "CRC"},
            {"type": "log", "message": "area ${CRC}"}]},
        {"id": "Mismatch", "steps": [{"type": "checksum", "path": "${DIR}/fw.bin", "expect": "${BAD}"}]},
        {"id": "MismatchContinue", "steps": [
            {"type": "checksum", "path": "${DIR}/fw.bin", "expect": "${BAD}", "saveAs": "CRC", "onFail": "continue"},
            {"type": "log", "message": "continued ${CRC}"}]},
        {"id": "Missing", "steps": [{"type": "checksum", "path": "${DIR}/none.bin"}]},
        {"id": "NoFile", "steps": [{"type": "checksum", "file": "不存在"}]},
        {"id": "BadHex", "steps": [{"type": "checksum", "hex": "${SN}Z"}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Hex", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("4B37 0x374B 9"), qPrintable(log.join('|')));
    QCOMPARE(runFlow(runner, "Text", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("text CBF43926"));
    QCOMPARE(runFlow(runner, "Path", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("path CBF43926 9"), qPrintable(log.join('|')));
    QCOMPARE(runFlow(runner, "Range", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("range 6"));
    QCOMPARE(runFlow(runner, "Area", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("area CBF43926"));
    log.clear();
    QCOMPARE(runFlow(runner, "Mismatch", &log), FlowRunner::Result::Failed);
    QVERIFY2(log.join('|').contains("12345678"), qPrintable(log.join('|')));
    QCOMPARE(runFlow(runner, "MismatchContinue", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("continued CBF43926"));
    QCOMPARE(runFlow(runner, "Missing", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "NoFile", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "BadHex", &log), FlowRunner::Result::Failed);
    // 运行前检查：文件区里找不到的文件提前报出来；电脑上的路径、找得到的文件不报
    const QList<Flow> checked = makeFlows(R"json([{"id": "Pre", "steps": [
        {"type": "checksum", "file": "不存在"}, {"type": "checksum", "file": "0x1234", "fileBy": "tag"},
        {"type": "checksum", "path": "/none/x.bin"}]}])json");
    const QStringList problems = transferProblems(checked, "Pre", files, {});
    QCOMPARE(problems.size(), 1);
    QVERIFY2(problems.first().startsWith(QStringLiteral("校验「不存在」")), qPrintable(problems.first()));

    // 大文件算到一半停止：按取消结束，之后回来的结果不认，接着能再跑
    QFile big(dir.filePath("big.bin"));
    QVERIFY(big.open(QIODevice::WriteOnly));
    big.resize(qint64(256) << 20);
    big.close();
    runner.setFlows(makeFlows(R"json([
        {"id": "Big", "steps": [{"type": "checksum", "path": "${DIR}/big.bin", "saveAs": "CRC"}]},
        {"id": "Small", "steps": [{"type": "checksum", "path": "${DIR}/fw.bin", "saveAs": "CRC"},
                                  {"type": "log", "message": "small ${CRC}"}]}])json"));
    QSignalSpy finished(&runner, &FlowRunner::finished);
    QVERIFY(runner.start("Big"));
    QVERIFY(runner.monitorText().contains(QStringLiteral("计算校验")));
    runner.stop();
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).value<FlowRunner::Result>(), FlowRunner::Result::Cancelled);
    log.clear();
    QCOMPARE(runFlow(runner, "Small", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("small CBF43926"));

    // 写错的配置
    Step step;
    QString error;
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"text", "a"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AZ"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"model", "CRC-99"}}, step, "x", &error));
    QVERIFY(error.contains("CRC-99"));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"model", "CRC-8"},
                                        {"spec", QJsonObject{{"width", 8}}}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"spec", QJsonObject{{"width", 8}, {"poly", "0x1FF"}}}},
                            step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"range", QJsonObject{{"start", -1}}}},
                            step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"output", QJsonObject{{"base", "oct"}}}},
                            step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA"}, {"sizeAs", "1X"}}, step, "x", &error));
    // 带变量的十六进制运行时才检查；不写 model 是 CRC-32
    QVERIFY2(Step::fromJson(QJsonObject{{"type", "checksum"}, {"hex", "AA ${X}"}}, step, "x", &error), qPrintable(error));
    QCOMPARE(step.checksum.preset, QStringLiteral("CRC-32"));
    QCOMPARE(step.toJson().value("model").toString(), QStringLiteral("CRC-32"));

    // 代码视图：issue 里的写法和出错行号
    Flow flow;
    int line = 0;
    QVERIFY2(FlowCode::parse(QStringLiteral("flow F {\n"
                                            "    CRC = checksum hex \"AA 55 ${CMD}\" model \"CRC-16/MODBUS\" order little\n"
                                            "    FW_CRC, FW_SIZE = checksum path \"${FW_PATH}\" expect \"${EXPECT_CRC}\" on_fail continue\n"
                                            "    _, N = checksum file tag \"${TARGET}\" output dec\n"
                                            "}\n"),
                             &flow, &error, &line),
             qPrintable(error));
    QCOMPARE(int(flow.steps.size()), 3);
    QCOMPARE(flow.steps[0].saveAs, QStringLiteral("CRC"));
    QVERIFY(!flow.steps[0].checksum.output.bigEndian);
    QCOMPARE(flow.steps[1].sizeAs, QStringLiteral("FW_SIZE"));
    QVERIFY(flow.steps[1].continueOnFail);
    QCOMPARE(flow.steps[2].fileBy, FileStore::Match::Tag);
    QVERIFY(flow.steps[2].saveAs.isEmpty());
    QVERIFY(stepVariableNames(flow).contains(QStringLiteral("FW_SIZE")));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    log \"a\"\n    checksum hex \"AA\" model \"CRC-99\"\n}\n"), &flow,
                             &error, &line));
    QCOMPARE(line, 3);
    QVERIFY2(error.contains("CRC-99") && !error.contains("(checksum)"), qPrintable(error));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    checksum url \"a\"\n}\n"), &flow, &error, &line));

    // 模型写变量：保存时不检查，运行时按变量的值找预设
    QVERIFY2(FlowCode::parse(QStringLiteral("flow F {\n    CRC = checksum text \"123456789\" model \"${M}\"\n    log \"var ${CRC}\"\n}\n"),
                             &flow, &error, &line), qPrintable(error));
    QCOMPARE(flow.steps[0].checksum.preset, QStringLiteral("${M}"));
    QVERIFY(FlowCode::format(flow).contains(QStringLiteral("model \"${M}\"")));
    FlowRunner varRunner;
    varRunner.setFlows({flow});
    varRunner.setVariables(Variables{{"M", "CRC-16/MODBUS"}});
    log.clear();
    QCOMPARE(runFlow(varRunner, "F", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("var 4B37"), qPrintable(log.join('|')));
    varRunner.setVariables(Variables{{"M", "CRC-99"}});
    log.clear();
    QCOMPARE(runFlow(varRunner, "F", &log), FlowRunner::Result::Failed);
    QVERIFY2(log.join('|').contains("CRC-99"), qPrintable(log.join('|')));
}

// 遍历文件夹(#13)：文件区的文件夹 / 电脑上的文件夹，筛选、子文件夹、每次的变量、空文件夹
// 限定文件夹查找、通配符、取最新(#13 阶段 1)；遍历排序与 F_EXT / F_MTIME(阶段 3)
void TestAutomation::fileScopeAndSort()
{
    QTemporaryDir dir;
    const QDateTime base = QDateTime::currentDateTime().addDays(-1);
    auto make = [&](const QString &name, int minutes) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::WriteOnly))
            qFatal("写不了文件");
        f.write(name.toUtf8());
        f.flush();
        f.setFileTime(base.addSecs(minutes * 60), QFileDevice::FileModificationTime);
        f.close();
    };
    make("v1.bin", 1);
    make("v3.bin", 30);
    make("v2.bin", 10);
    make("x.hex", 5);
    FileStore files;
    auto addEntry = [&](const QString &name, const QString &folder) {
        FileEntry entry;
        entry.name = name;
        entry.folder = folder;
        entry.path = dir.filePath(name);
        return files.add(entry);
    };
    addEntry("v1.bin", "固件/V1");
    const QString v2 = addEntry("v2.bin", "固件/V2");
    const QString v3 = addEntry("v3.bin", "固件/V2");
    addEntry("x.hex", "固件");
    addEntry("v2.bin", "别处");

    // FileStore：范围、通配符、取最新
    QString error;
    FileStore::Scope scope{true, "固件/V2", false, false};
    QCOMPARE(files.find("v2.bin", FileStore::Match::Any, scope, &error), files.indexOf(v2));
    QCOMPARE(files.find("v2.bin", FileStore::Match::Any, &error), -1);  // 不限范围：两个同名
    QCOMPARE(files.find("*.bin", FileStore::Match::Any, scope, &error), -1);
    QVERIFY(error.contains("取最新"));
    scope.newest = true;
    QCOMPARE(files.find("*.bin", FileStore::Match::Any, scope, &error), files.indexOf(v3));
    scope = {true, "固件", true, true};
    QCOMPARE(files.find("*", FileStore::Match::Any, scope, &error), files.indexOf(v3));
    scope = {true, "固件", false, false};
    QCOMPARE(files.find("*.bin", FileStore::Match::Any, scope, &error), -1);
    QVERIFY(error.contains("文件夹「固件」"));

    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setVariables(Variables{{"DIR", dir.path()}, {"VER", "V2"}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Crc", "steps": [{"type": "checksum", "file": "*.bin", "folder": "固件/${VER}", "pick": "newest",
            "model": "CRC-32", "saveAs": "C"}, {"type": "log", "message": "crc ${C}"}]},
        {"id": "Send", "steps": [{"type": "transfer", "file": "*.bin", "folder": "固件", "subfolders": true, "pick": "newest"}]},
        {"id": "Miss", "steps": [{"type": "transfer", "file": "*.elf", "folder": "固件"}]},
        {"id": "Newest", "steps": [{"type": "repeat", "forEach": {"dir": "${DIR}", "sort": "newest"}, "steps": [
            {"type": "log", "message": "n ${F_INDEX} ${F_NAME} ${F_EXT} ${F_MTIME}"}]}]},
        {"id": "Desc", "steps": [{"type": "repeat", "forEach": {"folder": "固件", "recursive": true, "sort": "name_desc",
            "filter": "*.bin"}, "steps": [{"type": "log", "message": "d ${F_NAME}"}]}]},
        {"id": "Tag", "steps": [{"type": "file", "action": "tag", "file": "v*.bin", "folder": "固件/V2", "pick": "newest",
            "add": "最新"}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Crc", &log), FlowRunner::Result::Success);
    quint32 crc = 0;
    QVERIFY(FileEntry::crc32OfFile(dir.filePath("v3.bin"), &crc));
    QVERIFY2(log.join('|').contains(QString::number(crc, 16).toUpper()), qPrintable(log.join('|')));

    QStringList requests;
    QObject context;
    QObject::connect(&runner, &FlowRunner::transferRequested, &context, [&](const QString &file) {
        requests.append(file);
        QTimer::singleShot(5, &context, [&runner] { runner.transferFinished(true, "ok"); });
    });
    QCOMPARE(runFlow(runner, "Send"), FlowRunner::Result::Success);
    QCOMPARE(requests, QStringList{v3});  // 找好后按编号交给主窗口
    QCOMPARE(runFlow(runner, "Miss"), FlowRunner::Result::Failed);
    QCOMPARE(requests.size(), 1);

    log.clear();
    QCOMPARE(runFlow(runner, "Newest", &log), FlowRunner::Result::Success);
    const QStringList n = log.filter(QRegularExpression("^n "));
    QCOMPARE(n.size(), 4);
    QVERIFY2(n.at(0).startsWith("n 1 v3.bin bin " + base.addSecs(1800).toString("yyyy-MM-dd HH:mm")), qPrintable(n.join('|')));
    QVERIFY(n.at(3).startsWith("n 4 v1.bin bin"));
    log.clear();
    QCOMPARE(runFlow(runner, "Desc", &log), FlowRunner::Result::Success);
    QCOMPARE(log.filter(QRegularExpression("^d ")), (QStringList{"d v3.bin", "d v2.bin", "d v1.bin"}));
    QCOMPARE(runFlow(runner, "Tag"), FlowRunner::Result::Success);
    QCOMPARE(files.at(files.indexOf(v3)).tags, QStringList{"最新"});

    // JSON 往返与代码视图往返
    const QString code = QStringLiteral(
        "flow F {\n"
        "    transfer \"*.bin\" in \"固件/${VER}\" subfolders newest refresh no_download\n"
        "    C = checksum file \"*.hex\" in \"固件\" newest model \"CRC-32\"\n"
        "    file tag \"${F}\" in \"固件\" add \"A\"\n"
        "    foreach F in folder \"固件\" sort oldest refresh {\n"
        "    }\n"
        "}\n");
    Flow flow;
    int line = 0;
    QVERIFY2(FlowCode::parse(code, &flow, &error, &line), qPrintable(error));
    const Step &t = flow.steps.at(0);
    QVERIFY(t.fileScoped && t.fileSubfolders && t.fileNewest && t.fileRefresh && !t.fileDownload);
    QCOMPARE(t.fileFolder, QString("固件/${VER}"));
    QVERIFY(flow.steps.at(1).fileScoped && flow.steps.at(1).fileNewest);
    QCOMPARE(flow.steps.at(3).forEachSort, QString("oldest"));
    QVERIFY(flow.steps.at(3).fileRefresh);
    QCOMPARE(FlowCode::format(flow).trimmed(), code.trimmed());
    Step back;
    QVERIFY(Step::fromJson(t.toJson(), back, "x", &error));
    QCOMPARE(back.toJson(), t.toJson());
    QVERIFY(!FlowCode::parse("flow F {\n    transfer \"a\" subfolders\n}\n", &flow, &error, &line));
    QVERIFY(!FlowCode::parse("flow F {\n    foreach F in dir \"x\" refresh {\n    }\n}\n", &flow, &error, &line));
}

void TestAutomation::forEachFolder()
{
    QTemporaryDir dir;
    QDir(dir.path()).mkpath("sub");
    const QStringList names{"a10.bin", "a2.bin", "note.txt", "sub/c.HEX"};
    for (const QString &name : names) {
        QFile f(dir.filePath(name));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(name.toUtf8());
    }
    FileStore files;
    auto addEntry = [&](const QString &name, const QString &folder) {
        FileEntry entry;
        entry.name = name;
        entry.folder = folder;
        entry.path = dir.filePath(name);
        return files.add(entry);
    };
    const QString idA10 = addEntry("a10.bin", "固件");
    addEntry("a2.bin", "固件");
    addEntry("note.txt", "固件");
    addEntry("sub/c.HEX", "固件/子");
    addEntry("other.bin", "其他");

    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setVariables(Variables{{"DIR", dir.path()}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Area", "steps": [{"type": "repeat", "forEach": {"folder": "固件", "filter": "*.bin"}, "steps": [
            {"type": "log", "message": "item ${F_INDEX} ${F_NAME} ${F_SIZE} ${F}"}]}]},
        {"id": "AreaDeep", "steps": [{"type": "repeat", "forEach": {"folder": "固件", "filter": "*.bin *.hex", "recursive": true},
            "steps": [{"type": "log", "message": "deep ${F_NAME}"}]}]},
        {"id": "Disk", "steps": [{"type": "repeat", "forEach": {"dir": "${DIR}", "filter": "*.hex;*.bin", "recursive": true, "as": "G"},
            "steps": [{"type": "log", "message": "disk ${G_INDEX} ${G_NAME}"}]}]},
        {"id": "Break", "steps": [{"type": "repeat", "forEach": {"dir": "${DIR}"}, "steps": [
            {"type": "log", "message": "b ${F_NAME}"}, {"type": "break"}]}]},
        {"id": "Empty", "steps": [{"type": "repeat", "forEach": {"folder": "固件", "filter": "*.elf"}, "steps": [
            {"type": "log", "message": "never"}]}, {"type": "log", "message": "after"}]},
        {"id": "NoFolder", "steps": [{"type": "repeat", "forEach": {"folder": "不存在"}, "steps": []}]},
        {"id": "NoDir", "steps": [{"type": "repeat", "forEach": {"dir": "${DIR}/none"}, "steps": []}]}])json"));
    QStringList log;
    QList<QPair<int, int>> fileProgress;
    const auto monitor = connect(&runner, &FlowRunner::stepChanged, this, [&] {
        const auto task = runner.taskProgress();
        if (task.fileCount > 0)
            fileProgress.append({task.fileNumber, task.fileCount});
    });
    QCOMPARE(runFlow(runner, "Area", &log), FlowRunner::Result::Success);
    disconnect(monitor);
    QCOMPARE(fileProgress, (QList<QPair<int, int>>{{1, 2}, {2, 2}}));
    // 自然排序：a2 在 a10 前面
    QVERIFY2(log.contains("item 1 a2.bin 6 " + files.at(1).id), qPrintable(log.join('|')));
    QVERIFY2(log.contains("item 2 a10.bin 7 " + idA10), qPrintable(log.join('|')));
    QVERIFY(!log.join('|').contains("note.txt"));
    log.clear();
    QCOMPARE(runFlow(runner, "AreaDeep", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("deep sub/c.HEX") && !log.join('|').contains("other"), qPrintable(log.join('|')));
    log.clear();
    QCOMPARE(runFlow(runner, "Disk", &log), FlowRunner::Result::Success);
    QVERIFY2(log.contains("disk 1 a2.bin") && log.contains("disk 3 c.HEX"), qPrintable(log.join('|')));
    log.clear();
    QCOMPARE(runFlow(runner, "Break", &log), FlowRunner::Result::Success);
    QCOMPARE(log.filter(QRegularExpression("^b ")).size(), 1);
    log.clear();
    QCOMPARE(runFlow(runner, "Empty", &log), FlowRunner::Result::Success);
    QVERIFY(!log.contains("never") && log.contains("after"));
    QCOMPARE(runFlow(runner, "NoFolder", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "NoDir", &log), FlowRunner::Result::Failed);

    // JSON：和次数 / 条件不能同时写；文件夹二选一
    Step step;
    QString error;
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "repeat"}, {"times", 2}, {"forEach", QJsonObject{{"dir", "x"}}},
                                        {"steps", QJsonArray()}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "repeat"}, {"forEach", QJsonObject{}}, {"steps", QJsonArray()}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "repeat"}, {"forEach", QJsonObject{{"dir", "x"}, {"folder", "y"}}},
                                        {"steps", QJsonArray()}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "repeat"}, {"forEach", QJsonObject{{"dir", "x"}, {"as", "1G"}}},
                                        {"steps", QJsonArray()}}, step, "x", &error));

    // 代码视图
    Flow flow;
    int line = 0;
    QVERIFY2(FlowCode::parse(QStringLiteral("flow F {\n"
                                            "    foreach F in folder \"固件\" filter \"*.bin\" recursive {\n"
                                            "        log \"${F_NAME}\"\n"
                                            "    }\n"
                                            "    foreach FILE in dir \"${DIR}\" {\n    }\n"
                                            "}\n"),
                             &flow, &error, &line),
             qPrintable(error));
    QCOMPARE(int(flow.steps.size()), 2);
    QVERIFY(flow.steps[0].forEach && !flow.steps[0].forEachDisk && flow.steps[0].forEachRecursive);
    QCOMPARE(flow.steps[0].forEachFilter, QStringLiteral("*.bin"));
    QVERIFY(flow.steps[1].forEachDisk);
    QCOMPARE(flow.steps[1].forEachAs, QStringLiteral("FILE"));
    QVERIFY(stepVariableNames(flow).contains(QStringLiteral("FILE_PATH")));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    foreach F in disk \"x\" {\n    }\n}\n"), &flow, &error, &line));
    QCOMPARE(line, 2);
}

// 文件标签步骤(#13)：添加、移除、按前缀移除、标签已在别的文件上时失败 / 跳过 / 转移
void TestAutomation::fileTagStep()
{
    QTemporaryDir dir;
    FileStore files;
    auto addEntry = [&](const QString &name, const QStringList &tags) {
        FileEntry entry;
        entry.name = name;
        entry.tags = tags;
        entry.path = dir.filePath(name);
        return files.add(entry);
    };
    addEntry("a.bin", {"CRC:1111", "旧", "keep"});
    addEntry("b.bin", {"V2"});
    auto tagsOf = [&](int i) { return files.at(i).tags; };

    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setVariables(Variables{{"CRC", "ABCD"}, {"PATH_B", dir.filePath("b.bin")}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Tag", "steps": [{"type": "file", "file": "a.bin", "remove": "旧", "removePrefix": "CRC:",
                                 "add": ["CRC:${CRC}", "已校验"]}]},
        {"id": "ByPath", "steps": [{"type": "file", "file": "${PATH_B}", "add": "B"}]},
        {"id": "Conflict", "steps": [{"type": "file", "file": "b.bin", "add": "keep"}]},
        {"id": "Skip", "steps": [{"type": "file", "file": "b.bin", "add": ["keep", "x"], "onConflict": "skip"}]},
        {"id": "Move", "steps": [{"type": "file", "file": "b.bin", "add": "keep", "onConflict": "move"}]},
        {"id": "Missing", "steps": [{"type": "file", "file": "none", "add": "x"}]},
        {"id": "MissingContinue", "steps": [{"type": "file", "file": "none", "add": "x", "onFail": "continue"},
                                            {"type": "log", "message": "接着走"}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Tag", &log), FlowRunner::Result::Success);
    QCOMPARE(tagsOf(0), (QStringList{"keep", "CRC:ABCD", "已校验"}));
    QCOMPARE(runFlow(runner, "ByPath", &log), FlowRunner::Result::Success);
    QVERIFY(tagsOf(1).contains("B"));
    QCOMPARE(runFlow(runner, "Conflict", &log), FlowRunner::Result::Failed);
    QVERIFY(!tagsOf(1).contains("keep"));
    QCOMPARE(runFlow(runner, "Skip", &log), FlowRunner::Result::Success);
    QVERIFY(!tagsOf(1).contains("keep") && tagsOf(1).contains("x"));
    QCOMPARE(runFlow(runner, "Move", &log), FlowRunner::Result::Success);
    QVERIFY(tagsOf(1).contains("keep") && !tagsOf(0).contains("keep"));
    QCOMPARE(runFlow(runner, "Missing", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "MissingContinue", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走"));

    // 冲突时自动加编号：25B2 -> 25B2-2 -> 25B2-3，重跑幂等不漂移
    addEntry("c.bin", {});
    runner.setFlows(makeFlows(R"json([
        {"id": "Suffix", "steps": [
            {"type": "file", "file": "a.bin", "set": "25B2", "onConflict": "suffix"},
            {"type": "file", "file": "b.bin", "set": "25B2", "onConflict": "suffix"},
            {"type": "file", "file": "c.bin", "set": "25B2", "onConflict": "suffix"}]}])json"));
    QCOMPARE(runFlow(runner, "Suffix", &log), FlowRunner::Result::Success);
    QCOMPARE(tagsOf(0), QStringList{"25B2"});
    QCOMPARE(tagsOf(1), QStringList{"25B2-2"});
    QCOMPARE(tagsOf(2), QStringList{"25B2-3"});
    QCOMPARE(runFlow(runner, "Suffix", &log), FlowRunner::Result::Success);
    QCOMPARE(tagsOf(0), QStringList{"25B2"});
    QCOMPARE(tagsOf(1), QStringList{"25B2-2"});
    QCOMPARE(tagsOf(2), QStringList{"25B2-3"});

    Step step;
    QString error;
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"file", "a"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"add", "x"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"file", "a"}, {"add", "x"}, {"action", "delete"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"file", "a"}, {"add", "x"}, {"onConflict", "ask"}}, step, "x", &error));

    Flow flow;
    int line = 0;
    QVERIFY2(FlowCode::parse(QStringLiteral("flow F {\n"
                                            "    file tag \"${F}\" remove \"旧\" remove_prefix \"CRC:\" add \"CRC:${CRC}\" add \"已校验\" on_conflict move on_fail continue\n"
                                            "    file tag \"${F}\" set \"${CRC}\" on_conflict suffix\n"
                                            "}\n"),
                             &flow, &error, &line),
             qPrintable(error));
    QCOMPARE(flow.steps[0].tagsAdd, (QStringList{"CRC:${CRC}", "已校验"}));
    QCOMPARE(flow.steps[0].tagsRemove, QStringList{"旧"});
    QCOMPARE(flow.steps[0].tagRemovePrefix, QStringLiteral("CRC:"));
    QVERIFY(flow.steps[0].tagConflict == Step::TagConflict::Move && flow.steps[0].continueOnFail);
    QCOMPARE(flow.steps[1].tagConflict, Step::TagConflict::Suffix);
    QVERIFY(FlowCode::format(flow).contains(QStringLiteral("on_conflict suffix")));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    file tag \"a\"\n}\n"), &flow, &error, &line));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    file delete \"a\"\n}\n"), &flow, &error, &line));
}

// 文件操作的其他种类(#13 阶段 4、5)：三种文件各守规矩——导入的文件只改记录，关联文件夹里的改真实文件
// Modbus 读写：发命令(带变量)，等 MODBUS 结果行；读到的值存变量；FAIL / 超时按 on_fail 处理
void TestAutomation::modbusStep()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Read", "steps": [
            {"type": "set", "name": "ADDR", "value": "40001"},
            {"type": "modbus", "request": "R03 ${ADDR} 2", "saveAs": "V"},
            {"type": "modbus", "request": "W06 40010 ${V}"},
            {"type": "log", "message": "done ${V}"}]},
        {"id": "Fail", "steps": [{"type": "modbus", "request": "W 40002 1"}]},
        {"id": "FailGoOn", "steps": [{"type": "modbus", "request": "W 40002 1", "saveAs": "X", "onFail": "continue"},
            {"type": "log", "message": "继续"}]},
        {"id": "Timeout", "steps": [{"type": "modbus", "request": "R04 30001", "timeoutMs": 40}]}])json"));
    FakeDevice device(runner);
    device.replies.insert("R03 40001 2\n", {"无关的一行", "MODBUS READ 40001 5 6"});
    device.replies.insert("W06 40010 5 6\n", {"MODBUS OK 40010 5 6"});
    device.replies.insert("W 40002 1\n", {"MODBUS FAIL 40002 1 非法数据地址"});
    QStringList log;
    const FlowRunner::Result readResult = runFlow(runner, "Read", &log);
    QVERIFY2(readResult == FlowRunner::Result::Success, qPrintable(log.join(QLatin1Char(10))));
    QCOMPARE(device.received.value(0), QByteArray("R03 40001 2\n"));
    QVERIFY2(log.contains("done 5 6"), qPrintable(log.join('\n')));
    QCOMPARE(runner.variables().value("V"), QStringLiteral("5 6"));

    QCOMPARE(runFlow(runner, "Fail", &log), FlowRunner::Result::Failed);
    QVERIFY2(log.join('\n').contains(QStringLiteral("非法数据地址")), qPrintable(log.join('\n')));
    device.immediate = true;  // 连接当场回结果(命令写错时就是这样)
    QCOMPARE(runFlow(runner, "FailGoOn", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains(QStringLiteral("继续")));
    QCOMPARE(runFlow(runner, "Timeout", &log), FlowRunner::Result::Timeout);

    // 配置：默认超时不写；命令字不对、缺命令报错；代码视图来回一致
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonObject{{"type", "modbus"}, {"request", "R03 40001"}}, step, "第 1 步", &error));
    QCOMPARE(step.timeoutMs, Step::kDefaultModbusTimeoutMs);
    QCOMPARE(step.toJson(), (QJsonObject{{"type", "modbus"}, {"request", "R03 40001"}}));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "modbus"}, {"request", "X 40001"}}, step, "第 1 步", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "modbus"}, {"request", "R03"}}, step, "第 1 步", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "modbus"}}, step, "第 1 步", &error));
    const QList<Flow> flows = makeFlows(R"json([{"id": "M", "steps": [
        {"type": "modbus", "request": "W16 @2 速度 ${S} float32", "timeoutMs": 500, "saveAs": "R", "onFail": "continue"},
        {"type": "modbus", "request": "RAW 03 00 00 00 01"}]}])json");
    const QString code = FlowCode::format(flows.first());
    QVERIFY2(code.contains(QStringLiteral("R = modbus \"W16 @2 速度 ${S} float32\" timeout 500ms on_fail continue")), qPrintable(code));
    Flow parsed;
    int line = 0;
    QVERIFY2(FlowCode::parse(code, &parsed, &error, &line), qPrintable(error + "\n" + code));
    QCOMPARE(parsed.toJson(), flows.first().toJson());
    QVERIFY(!FlowCode::parse(QStringLiteral("flow X {\n    modbus \"READ 1\"\n}\n"), &parsed, &error, &line));
    QCOMPARE(line, 2);
    QVERIFY(Automation::flowNeedsDevice(flows, QStringLiteral("M")));
}

void TestAutomation::fileOperationSteps()
{
    QTemporaryDir dir;
    const auto write = [&](const QString &rel) {
        QDir().mkpath(QFileInfo(dir.filePath(rel)).absolutePath());
        QFile f(dir.filePath(rel));
        if (!f.open(QIODevice::WriteOnly))
            return QString();
        f.write("x");
        return dir.filePath(rel);
    };
    write("linked/a.bin");
    const QString outside = write("out/new.bin");
    const QString loosePath = write("loose/l.bin");
    FileStore files;
    files.addFolder("普通");
    files.addFolder("已校验");
    files.addFolder("关联");
    files.setFolderLocalPath("关联", dir.filePath("linked"));
    files.syncLinkedFolder("关联");
    FileEntry loose;
    loose.name = "l.bin";
    loose.path = loosePath;
    loose.folder = "普通";
    const QString looseId = files.add(loose);
    const auto entryOf = [&](const QString &id) { return files.at(files.indexOf(id)); };

    FlowRunner runner;
    runner.setFileStore(&files);
    runner.setRecordFolder(dir.filePath("out"));
    runner.setVariables(Variables{{"NEW", outside}, {"ID", ""}});
    runner.setFlows(makeFlows(R"json([
        {"id": "Fav", "steps": [{"type": "file", "action": "favorite", "file": "l.bin"}]},
        {"id": "Move", "steps": [{"type": "file", "action": "move", "file": "l.bin", "to": "已校验"}]},
        {"id": "MoveIntoLinked", "steps": [{"type": "file", "action": "move", "file": "l.bin", "to": "关联"}]},
        {"id": "MoveLinked", "steps": [{"type": "file", "action": "move", "file": "a.bin", "to": "普通"}]},
        {"id": "RenameLoose", "steps": [{"type": "file", "action": "rename", "file": "l.bin", "to": "固件"}]},
        {"id": "RenameLinked", "steps": [{"type": "file", "action": "rename", "file": "a.bin", "to": "b"}]},
        {"id": "RemoveLinked", "steps": [{"type": "file", "action": "remove", "file": "b.bin"}]},
        {"id": "Clear", "steps": [{"type": "file", "action": "tag", "file": "固件", "add": "A"},
                                  {"type": "file", "action": "tag", "file": "固件", "set": []}]},
        {"id": "ImportLoose", "steps": [{"type": "file", "action": "import", "file": "new.bin", "to": "普通", "saveAs": "ID"},
                                        {"type": "file", "action": "tag", "file": "${ID}", "add": "新"}]},
        {"id": "ImportLinked", "steps": [{"type": "file", "action": "import", "file": "${NEW}", "to": "关联"}]},
        {"id": "TagOutside", "steps": [{"type": "file", "file": "${NEW}", "add": "X", "importTo": "普通"}]},
        {"id": "TagOutsideNoImport", "steps": [{"type": "file", "file": "${NEW}", "add": "X"}]},
        {"id": "Sync", "steps": [{"type": "file", "action": "sync", "to": "关联"}]},
        {"id": "UploadNotOnline", "steps": [{"type": "file", "action": "upload", "file": "new.bin", "to": "普通"}]},
        {"id": "RemoveLoose", "steps": [{"type": "file", "action": "remove", "file": "固件"}]}])json"));

    QCOMPARE(runFlow(runner, "Fav"), FlowRunner::Result::Success);
    QVERIFY(entryOf(looseId).favorite);
    QCOMPARE(runFlow(runner, "Move"), FlowRunner::Result::Success);
    QCOMPARE(entryOf(looseId).folder, QStringLiteral("已校验"));
    QCOMPARE(runFlow(runner, "MoveIntoLinked"), FlowRunner::Result::Failed);  // 导入的文件不进关联文件夹
    QCOMPARE(entryOf(looseId).folder, QStringLiteral("已校验"));
    QCOMPARE(runFlow(runner, "MoveLinked"), FlowRunner::Result::Failed);  // 关联文件夹里的是真实文件，不能挪
    QCOMPARE(runFlow(runner, "RenameLoose"), FlowRunner::Result::Success);
    QCOMPARE(entryOf(looseId).name, QStringLiteral("固件"));
    QVERIFY(QFile::exists(loosePath));  // 原文件不动
    QCOMPARE(runFlow(runner, "RenameLinked"), FlowRunner::Result::Success);  // 真实文件改名，保留扩展名
    QVERIFY(QFile::exists(dir.filePath("linked/b.bin")) && !QFile::exists(dir.filePath("linked/a.bin")));
    QCOMPARE(runFlow(runner, "RemoveLinked"), FlowRunner::Result::Failed);  // 流程里不删真实文件
    QVERIFY(QFile::exists(dir.filePath("linked/b.bin")));
    QCOMPARE(runFlow(runner, "Clear"), FlowRunner::Result::Success);
    QVERIFY(entryOf(looseId).tags.isEmpty());

    QStringList log;
    QCOMPARE(runFlow(runner, "TagOutsideNoImport", &log), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "ImportLoose"), FlowRunner::Result::Success);  // 相对路径按测试记录文件夹
    const int imported = files.indexOfLocalPath(outside);
    QVERIFY(imported >= 0);
    QCOMPARE(files.at(imported).folder, QStringLiteral("普通"));
    QVERIFY(files.at(imported).tags.contains("新"));
    QCOMPARE(runFlow(runner, "TagOutside"), FlowRunner::Result::Success);  // 已在文件区，不重复导入
    QVERIFY(files.at(imported).tags.contains("X"));
    QCOMPARE(runFlow(runner, "ImportLinked"), FlowRunner::Result::Success);  // 复制进关联目录
    QVERIFY(QFile::exists(dir.filePath("linked/new.bin")));
    QVERIFY(QFile::exists(outside));
    write("linked/c.bin");
    QCOMPARE(runFlow(runner, "Sync"), FlowRunner::Result::Success);
    bool synced = false;
    for (int i = 0; i < files.count(); ++i)
        synced = synced || (files.at(i).folder == "关联" && QFileInfo(files.at(i).path).fileName() == "c.bin");
    QVERIFY(synced);
    QCOMPARE(runFlow(runner, "UploadNotOnline"), FlowRunner::Result::Failed);
    QCOMPARE(runFlow(runner, "RemoveLoose"), FlowRunner::Result::Success);
    QCOMPARE(files.indexOf(looseId), -1);
    QVERIFY(QFile::exists(loosePath));

    // 代码视图来回
    Flow flow;
    QString error;
    int line = 0;
    const QString code = QStringLiteral("flow F {\n"
                                        "    ID = file import \"out/a.bin\" to \"普通\"\n"
                                        "    file move \"${ID}\" to \"\"\n"
                                        "    file rename \"${ID}\" to \"app_${VER}\"\n"
                                        "    file favorite \"${ID}\"\n"
                                        "    file tag \"${ID}\" clear\n"
                                        "    file tag \"D:/x.bin\" import_to \"普通\" set \"A\" add \"B\"\n"
                                        "    file upload \"log.csv\" to \"云/日志\"\n"
                                        "    file sync \"云\" subfolders\n"
                                        "    file remove \"${ID}\" on_fail continue\n"
                                        "}\n");
    QVERIFY2(FlowCode::parse(code, &flow, &error, &line), qPrintable(error));
    QCOMPARE(int(flow.steps.size()), 9);
    QCOMPARE(flow.steps[0].saveAs, QStringLiteral("ID"));
    QCOMPARE(flow.steps[0].fileTo, QStringLiteral("普通"));
    QVERIFY(flow.steps[1].fileTo.isEmpty());
    QCOMPARE(flow.steps[5].fileImportTo, QStringLiteral("普通"));
    QCOMPARE(flow.steps[5].tagsSet, QStringList{"A"});
    QVERIFY(flow.steps[7].fileSubfolders && flow.steps[7].fileTo == QStringLiteral("云"));
    QCOMPARE(FlowCode::format(flow).trimmed(), code.trimmed());
    // JSON 来回
    for (const Step &step : flow.steps) {
        Step again;
        QVERIFY2(Step::fromJson(step.toJson(), again, "x", &error), qPrintable(error));
        QCOMPARE(again.toJson(), step.toJson());
    }
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    file rename \"a\"\n}\n"), &flow, &error, &line));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    file move \"a\" add \"x\"\n}\n"), &flow, &error, &line));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    file favorite \"a\" to \"b\"\n}\n"), &flow, &error, &line));
    Step step;
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"action", "upload"}, {"file", "a"}}, step, "x", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "file"}, {"action", "sync"}}, step, "x", &error));
}

// 代码视图里的 var：声明方案变量，保存时写进 "variables"，打开时按方案变量填回来
void TestAutomation::varDeclarations()
{
    Flow flow;
    QString error;
    int line = 0;
    QVERIFY2(FlowCode::parse(QStringLiteral(R"(flow FolderCrcTag "文件夹校验" {
    var CRC_FOLDER = "固件/主控" ask label "目标文件夹" choices("固件/主控", "固件/驱动")
    var CRC_MODEL = "CRC-32" ask
    local N = "0"
    foreach F in folder "${CRC_FOLDER}" {
        CRC = checksum file "${F}" model "${CRC_MODEL}"
    }
}
)"), &flow, &error, &line), qPrintable(error));
    QCOMPARE(flow.variables.size(), 2);
    QCOMPARE(flow.variables[0].name, QStringLiteral("CRC_FOLDER"));
    QCOMPARE(flow.variables[0].label, QStringLiteral("目标文件夹"));
    QCOMPARE(flow.variables[0].choices, (QStringList{"固件/主控", "固件/驱动"}));
    QVERIFY(flow.variables[1].ask && flow.variables[1].choices.isEmpty());
    QVERIFY(!flow.toJson().contains("variables"));  // 不存进流程本身

    // 排版再读回来一样
    const QString code = FlowCode::format(flow);
    QVERIFY2(code.contains(QStringLiteral("var CRC_FOLDER = \"固件/主控\" ask label \"目标文件夹\" choices(\"固件/主控\", \"固件/驱动\")")),
             qPrintable(code));
    Flow again;
    QVERIFY2(FlowCode::parse(code, &again, &error, &line), qPrintable(error));
    QCOMPARE(again.variables.size(), 2);
    QCOMPARE(again.variables[1].value, QStringLiteral("CRC-32"));

    // 写进配置：没定义过的新建，已有的改值、保留其他设置(static)
    AutomationStore store;
    QJsonObject config{{"variables", QJsonObject{{"CRC_MODEL", QJsonObject{{"value", "CRC-8"}, {"static", true}}}}},
                       {"flows", QJsonArray{flow.toJson()}}};
    QStringList errors;
    QVERIFY(!store.load(config, nullptr, &errors));  // 还没定义 CRC_FOLDER
    AutomationStore::mergeDeclarations(config, flow.variables);
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.variables().value("CRC_FOLDER"), QStringLiteral("固件/主控"));
    QCOMPARE(store.variables().value("CRC_MODEL"), QStringLiteral("CRC-32"));
    QVERIFY(store.variableInput("CRC_FOLDER").ask);
    QCOMPARE(store.variableInput("CRC_FOLDER").choices.size(), 2);
    QVERIFY(store.toJson().value("variables").toObject().value("CRC_MODEL").toObject().value("static").toBool());
    // 打开代码视图时填回来：只列流程用到的方案变量
    const QList<VariableDecl> decls = store.declarationsFor(*store.findFlow("FolderCrcTag"));
    QCOMPARE(decls.size(), 2);
    QCOMPARE(decls[0].label, QStringLiteral("目标文件夹"));

    // 写错的
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    var A = \"1\"\n    var A = \"2\"\n}\n"), &flow, &error, &line));
    QCOMPARE(line, 3);
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    var A = \"C\" choices(\"A\", \"B\")\n}\n"), &flow, &error, &line));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F (A) {\n    var A = \"1\"\n}\n"), &flow, &error, &line));

    // 可选值由程序生成：全部校验模型、文件区的文件夹(跟着文件区实时变)
    FileStore files;
    files.addFolder("固件");
    files.addFolder("主控", "固件");
    setChoiceSourceFiles(&files);
    QVERIFY2(FlowCode::parse(QStringLiteral("flow G {\n"
                                            "    var M = \"CRC-32\" ask choices(checksum_models)\n"
                                            "    var D = \"固件/主控\" ask choices(file_folders)\n"
                                            "    log \"${M} ${D}\"\n}\n"),
                             &flow, &error, &line), qPrintable(error));
    QCOMPARE(flow.variables[0].choicesFrom, QStringLiteral("checksumModels"));
    QVERIFY(FlowCode::format(flow).contains(QStringLiteral("choices(file_folders)")));
    QJsonObject sourced{{"flows", QJsonArray{flow.toJson()}}};
    AutomationStore::mergeDeclarations(sourced, flow.variables);
    AutomationStore live;
    QVERIFY2(live.load(sourced, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(live.variableInput("M").choices.size(), Checksum::presets().size());
    QCOMPARE(live.variableInput("D").choices, (QStringList{"固件", "固件/主控"}));
    files.addFolder("驱动", "固件");
    QVERIFY(live.variableInput("D").choices.contains("固件/驱动"));  // 文件区新建的文件夹马上能选
    QCOMPARE(live.toJson().value("variables").toObject().value("D").toObject().value("choicesFrom").toString(),
             QStringLiteral("fileFolders"));
    QVERIFY(!live.toJson().value("variables").toObject().value("D").toObject().contains("choices"));
    QCOMPARE(live.declarationsFor(*live.findFlow("G")).at(1).choicesFrom, QStringLiteral("fileFolders"));
    // 文件夹删掉了也能读配置(值在运行前询问时再检查)
    files.removeFolder("固件/主控");
    QVERIFY(live.load(live.toJson(), nullptr, &errors));
    QVERIFY(!live.variableInput("D").check("固件/主控").isEmpty());
    setChoiceSourceFiles(nullptr);
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    var A = \"1\" choices(colors)\n}\n"), &flow, &error, &line));
    QVERIFY(!FlowCode::parse(QStringLiteral("flow F {\n    var A = \"CRC-99\" choices(checksum_models)\n}\n"), &flow, &error, &line));
    QVERIFY(!live.load(QJsonObject{{"variables", QJsonObject{{"X", QJsonObject{{"value", ""}, {"choicesFrom", "colors"}}}}}},
                       nullptr, &errors));
}

void TestAutomation::scriptChoicesResolveAndRoundTrip()
{
    FileStore files;
    files.addFolder("A");
    files.addFolder("Flash", "A");
    files.addFolder("B");
    files.addFolder("Flash", "B");
    setChoiceSourceFiles(&files);
    const auto resetSource = qScopeGuard([] { setChoiceSourceFiles(nullptr); });
    const QString script = QStringLiteral("const root = ctx.var('CUSTOMER') + '/';\n"
                                          "return ctx.files.folders().filter(p => p.startsWith(root))"
                                          ".map(p => ({label: p.slice(root.length), value: p}));");
    Flow flow;
    QString error;
    QVERIFY(FlowCode::parse(QStringLiteral("flow F {\nlog \"${DIR}\"\n}\n"), &flow, &error));
    flow.variables = {{"CUSTOMER", "A", true, {}, {}, {}, {}, false},
                      {"DIR", "A/Flash", true, {}, {}, {}, script, false}};
    Flow parsed;
    QVERIFY2(FlowCode::parse(FlowCode::format(flow), &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.variables.at(1).choicesScript, script);
    QJsonObject config{{"flows", QJsonArray{parsed.toJson()}}};
    AutomationStore::mergeDeclarations(config, parsed.variables);
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    auto input = store.variableInput("DIR");
    QVERIFY2(input.choiceError.isEmpty(), qPrintable(input.choiceError));
    QCOMPARE(input.choices, (QStringList{"A/Flash"}));
    QCOMPARE(input.choiceLabels.value("A/Flash"), QStringLiteral("Flash"));
    QCOMPARE(store.askVariables("F"), (QStringList{"CUSTOMER", "DIR"}));
    QCOMPARE(store.declarationsFor(*store.findFlow("F")).size(), 2);
    QVERIFY(!store.setVariableValues({{"CUSTOMER", "B"}, {"DIR", "A/Flash"}}));
    QVERIFY(store.setVariableValues({{"CUSTOMER", "B"}, {"DIR", "B/Flash"}}, &error));
    QCOMPARE(store.variableInput("DIR").choices, (QStringList{"B/Flash"}));
    QVERIFY(store.load(store.toJson(), nullptr, &errors));
    QCOMPARE(store.variableInput("DIR").choicesScript, script);

    input = {};
    input.choicesScript = QStringLiteral("return [];");
    QVERIFY(!resolveVariableChoices(input, {}).check("manual").isEmpty());
    input.allowCustom = true;
    QVERIFY(resolveVariableChoices(input, {}).check("manual").isEmpty());
    input.choicesScript = QStringLiteral("while (true) {}");
    QVERIFY(!resolveVariableChoices(input, {}).choiceError.isEmpty());
    input.choicesScript = QStringLiteral("return ['ok', {}];");
    const auto invalid = resolveVariableChoices(input, {});
    QVERIFY(!invalid.choiceError.isEmpty());
    QVERIFY(invalid.choices.isEmpty());
}

void TestAutomation::runInputsBelongToEachFlow()
{
    const QString code = QStringLiteral(R"flow(flow Tag {
        var CRC_FOLDER = "old"
        inputs {
            input CRC_FOLDER label "客户目录" choices_js "return [{label: '${notGlobal}', value: 'tag'}];"
        }
        log "${CRC_FOLDER}"
    })flow");
    Flow tag;
    QString error;
    QVERIFY2(FlowCode::parse(code, &tag, &error), qPrintable(error));
    QVERIFY(tag.runInputs);
    Flow parsed;
    QVERIFY2(FlowCode::parse(FlowCode::format(tag), &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.toJson(), tag.toJson());

    Flow upgrade = tag;
    upgrade.id = QStringLiteral("Upgrade");
    upgrade.runInputs->clear();
    Flow legacy = upgrade;
    legacy.id = QStringLiteral("Legacy");
    legacy.runInputs.reset();
    Flow check = tag;
    check.id = QStringLiteral("Check");
    VariableInput plain;
    plain.choices = {QStringLiteral("check")};
    *check.runInputs = {{QStringLiteral("CRC_FOLDER"), plain}};
    const QJsonObject globals{{"CRC_FOLDER", QJsonObject{{"value", "old"}, {"ask", true},
                                                           {"choices", QJsonArray{"old"}}}}};
    const QJsonObject config{{"variables", globals}, {"flows", QJsonArray{
        tag.toJson(), check.toJson(), upgrade.toJson(), legacy.toJson()}}};
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.askVariables("Tag"), QStringList{"CRC_FOLDER"});
    QCOMPARE(store.askVariables("Check"), QStringList{"CRC_FOLDER"});
    QCOMPARE(store.askVariables("Legacy"), QStringList{"CRC_FOLDER"});
    QVERIFY(store.askVariables("Upgrade").isEmpty());
    QCOMPARE(store.flowVariableInput("Tag", "CRC_FOLDER").choiceLabels.value("tag"), QStringLiteral("${notGlobal}"));
    QCOMPARE(store.flowVariableInput("Check", "CRC_FOLDER").choices, QStringList{"check"});
    QCOMPARE(store.flowVariableInput("Legacy", "CRC_FOLDER").choices, QStringList{"old"});
    QVERIFY(!store.setVariableValues({{"CRC_FOLDER", "check"}}, &error, "Tag"));
    QVERIFY(store.setVariableValues({{"CRC_FOLDER", "tag"}}, &error, "Tag"));
    QCOMPARE(store.runtimeFlows().at(2).steps.front().message, QStringLiteral("tag"));
    QVERIFY2(store.load(store.toJson(), nullptr, &errors), qPrintable(errors.join('\n')));
    QCOMPARE(store.variables().value("CRC_FOLDER"), QStringLiteral("tag"));
    QVERIFY(store.askVariables("Upgrade").isEmpty());
    const QJsonObject missing{{"flows", QJsonArray{tag.toJson()}}};
    QVERIFY(!store.load(missing, nullptr, &errors));
    QVERIFY(errors.join('\n').contains(QStringLiteral("没有对应的全局变量")));
}

// 不用连接设备就能运行的流程：没有发送、等待、传输、通道发送(子流程里也没有)
void TestAutomation::flowNeedsDeviceCheck()
{
    const QList<Flow> flows = makeFlows(R"json([
        {"id": "Local", "steps": [{"type": "repeat", "forEach": {"dir": "/tmp"}, "steps": [
            {"type": "checksum", "path": "${F}"}, {"type": "log", "message": "x"}]}]},
        {"id": "CallsLocal", "steps": [{"type": "call", "flow": "Local"}]},
        {"id": "Sends", "steps": [{"type": "if", "condition": {"op": "exists"}, "then": [{"type": "send", "data": "A"}]}]},
        {"id": "CallsSends", "steps": [{"type": "call", "flow": "Sends"}]},
        {"id": "CleanupWaits", "steps": [{"type": "log", "message": "a"}],
         "cleanup": [{"type": "wait", "match": "OK", "timeoutMs": 100}]},
        {"id": "Self", "steps": [{"type": "call", "flow": "Self"}]},
        {"id": "EachArea", "steps": [{"type": "repeat", "forEach": {"folder": "固件"}, "steps": [{"type": "log", "message": "x"}]}]},
        {"id": "EachDisk", "steps": [{"type": "repeat", "forEach": {"dir": "/tmp"}, "steps": [{"type": "log", "message": "x"}]}]}])json");
    // 用不用文件区：用的话运行前先同步关联本机目录的文件夹(#14)
    QVERIFY(flowUsesFileArea(flows, "Local"));
    QVERIFY(flowUsesFileArea(flows, "CallsLocal"));
    QVERIFY(flowUsesFileArea(flows, "EachArea"));
    QVERIFY(!flowUsesFileArea(flows, "EachDisk"));
    QVERIFY(!flowUsesFileArea(flows, "Sends"));
    QVERIFY(!flowUsesFileArea(flows, "Self"));
    QVERIFY(!flowNeedsDevice(flows, "Local"));
    QVERIFY(!flowNeedsDevice(flows, "CallsLocal"));
    QVERIFY(flowNeedsDevice(flows, "Sends"));
    QVERIFY(flowNeedsDevice(flows, "CallsSends"));
    QVERIFY(flowNeedsDevice(flows, "CleanupWaits"));
    QVERIFY(!flowNeedsDevice(flows, "Self"));
}

QTEST_GUILESS_MAIN(TestAutomation)
#include "tst_automation.moc"

// 扩展步骤(#9，扩展系统已移除)：老流程里的配置照常读写不丢，运行时按失败处理(onFail continue 时接着走)
void TestAutomation::extensionStep()
{
    FlowRunner runner;
    runner.setFlows(makeFlows(R"json([
        {"id": "Old", "steps": [{"type": "extension", "step": "acme.readReg", "args": {"address": "1"}, "saveAs": "REG"}]},
        {"id": "Continue", "steps": [{"type": "extension", "step": "other.none", "onFail": "continue"},
                                     {"type": "log", "message": "接着走"}]}])json"));
    QStringList log;
    QCOMPARE(runFlow(runner, "Old", &log), FlowRunner::Result::Failed);
    QVERIFY2(log.join('|').contains("acme.readReg") && log.join('|').contains("已不再支持"), qPrintable(log.join('|')));
    QCOMPARE(runFlow(runner, "Continue", &log), FlowRunner::Result::Success);
    QVERIFY(log.contains("接着走"));

    // JSON：参数写数字、true / false 也行(存成文字)；参数名要像变量名；没有 step 不行
    Step step;
    QString error;
    QVERIFY(Step::fromJson(QJsonObject{{"type", "extension"}, {"step", "acme.x"},
                                       {"args", QJsonObject{{"n", 3}, {"on", true}}}}, step, "step", &error));
    QCOMPARE(step.extensionArgs, (QList<QPair<QString, QString>>{{"n", "3"}, {"on", "true"}}));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "extension"}}, step, "step", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "extension"}, {"step", "acme.x"}, {"args", QJsonObject{{"a b", "1"}}}},
                            step, "step", &error));
    QVERIFY(!Step::fromJson(QJsonObject{{"type", "extension"}, {"step", "acme.x"}, {"args", QJsonArray{1}}},
                            step, "step", &error));
    // saveAs 算运行中的变量
    Flow flow;
    const QJsonObject flowJson = QJsonDocument::fromJson(R"json({"id": "F", "steps": [
        {"type": "extension", "step": "acme.x", "saveAs": "OUT"}]})json").object();
    QVERIFY(Flow::fromJson(flowJson, flow, &error));
    QVERIFY(runtimeVariableNames(flow).contains("OUT"));
    // 代码视图
    const QString code = FlowCode::format(flow);
    QVERIFY2(code.contains(QStringLiteral("OUT = ext \"acme.x\"")), qPrintable(code));
}

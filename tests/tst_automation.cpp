// 自动化流程引擎(src/automation/)的单元测试。
// 运行：构建后执行 ctest，或者直接运行 tst_automation 这个程序
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include "automation/condition.h"
#include "automation/extractor.h"
#include "automation/rule.h"

using namespace Automation;

namespace {

// 用 JSON 写提取规则，跟用户在配置文件里写的一样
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
};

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

QTEST_GUILESS_MAIN(TestAutomation)
#include "tst_automation.moc"

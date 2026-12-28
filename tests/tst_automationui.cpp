// 自动化相关对话框的界面测试：按 objectName 找到控件，像用户一样改，再看对话框交出来的配置对不对。
// 引擎的检查在 tst_automation 里测；这里只测界面有没有把填的内容正确地拼成配置
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QToolButton>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTableWidget>
#include <QTest>
#include <QTimer>

#include "automation/automationstore.h"
#include "automation/choiceapi.h"
#include "automation/describe.h"
#include "comm/filetransfer.h"
#include "data/filestore.h"
#include "ui/codeeditor.h"
#include "ui/flowdialog.h"
#include "ui/flowcodehighlighter.h"
#include "ui/folderchooser.h"
#include "ui/modbuscommandeditor.h"
#include "ui/ruledialog.h"
#include "ui/stepdialog.h"
#include "ui/variableprompt.h"

using namespace Automation;

class TestAutomationUi : public QObject
{
    Q_OBJECT
private slots:
    void checksumStepForm();
    void modbusStepForm();
    void forEachAndFileTagForm();
    void fileScopeForm();
    void flowCodeHighlight();
    void transferByTagVariable();
    void transferLegacyOptions();
    void waitForBytes();
    void conditionGroupForm();
    void recordColumns();
    void callStepParameters();
    void exprWhileAndReturnUi();
    void flowDialogVisualCodeSync();
    void flowCodeLiveCheck();
    void flowCodeSaveAndFormat();
    void ruleTimerAndBytes();
    void ruleConditionGroup();
    void variablePromptFillsValues();
    void variablePromptRejectsInvalid();
    void variablePromptUpdatesScriptChoices();
    void flowEditorShowsReferencedGlobals();
    void flowEditorUsesVariableChoices();
    void flowEditorCreatesGlobalVariable();
    void flowEditorChangesGlobalInputType();
    void flowEditorFiltersFoldersWithGlobalExpression();
    void flowEditorSavesRunInputs();
    void folderChoicesKeepTheirHierarchy();
    void extensionStepForm();
    void matchEditorKeepsIgnoreCase();
};

static QPushButton *okButton(QWidget *dialog)
{
    auto *buttons = dialog->findChild<QDialogButtonBox *>();
    return buttons ? buttons->button(QDialogButtonBox::Ok) : nullptr;
}

static void selectData(QComboBox *box, const QVariant &data)
{
    const int index = box->findData(data);
    QVERIFY2(index >= 0, qPrintable(data.toString()));
    box->setCurrentIndex(index);
}

// 传输：查找方式选「标签」，匹配值选变量 → file 写 ${变量}、fileBy 是 tag
void TestAutomationUi::transferByTagVariable()
{
    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("固件");
    entry.tags = {QStringLiteral("7583")};
    entry.path = QStringLiteral("/tmp/firmware.bin");
    files.add(entry);

    Step step;
    step.type = Step::Type::Transfer;
    const Variables variables{{QStringLiteral("FLASH_TARGET"), QStringLiteral("7583")}};
    StepDialog dialog(step, {}, {}, nullptr, &files, variables);
    auto *by = dialog.findChild<QComboBox *>(QStringLiteral("transferFileBy"));
    auto *file = dialog.findChild<QComboBox *>(QStringLiteral("transferFile"));
    QVERIFY(by && file);

    selectData(by, int(FileStore::Match::Tag));
    QVERIFY(file->findData(QStringLiteral("7583")) >= 0);  // 按标签时列的是标签
    selectData(file, QStringLiteral("${FLASH_TARGET}"));
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().file, QStringLiteral("${FLASH_TARGET}"));
    QCOMPARE(dialog.step().fileBy, FileStore::Match::Tag);

    // 换回按文件名：列的是文件名
    selectData(by, int(FileStore::Match::Name));
    QVERIFY(file->findData(QStringLiteral("固件")) >= 0);
    QCOMPARE(dialog.step().fileBy, FileStore::Match::Name);
}

// 老流程：没写查找方式、写的是变量，传输方式记在文件上 → 打开时按变量现在的值认出是标签，并填上文件上的传输方式
void TestAutomationUi::transferLegacyOptions()
{
    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("固件");
    entry.tags = {QStringLiteral("7583")};
    entry.path = QStringLiteral("/tmp/firmware.bin");
    entry.hasLegacyOptions = true;
    entry.legacyOptions.protocol = TransferOptions::Protocol::Xmodem1K;
    files.add(entry);

    Step step;
    step.type = Step::Type::Transfer;
    step.file = QStringLiteral("${FLASH_TARGET}");
    step.fileBy = FileStore::Match::Any;
    const Variables variables{{QStringLiteral("FLASH_TARGET"), QStringLiteral("7583")}};
    StepDialog dialog(step, {}, {}, nullptr, &files, variables);
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().fileBy, FileStore::Match::Tag);
    QCOMPARE(dialog.step().file, QStringLiteral("${FLASH_TARGET}"));
    QVERIFY(dialog.step().ownTransferOptions);
    QCOMPARE(dialog.step().transferOptions.protocol, TransferOptions::Protocol::Xmodem1K);
}

// Modbus 读写：表单拼命令写进「命令」；手改命令读回表单；命令字写错不能确定
void TestAutomationUi::modbusStepForm()
{
    Step step;
    step.type = Step::Type::Modbus;
    step.timeoutMs = Step::kDefaultModbusTimeoutMs;
    step.modbusRequest = QStringLiteral("R03 40001");
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {});
    auto *request = dialog.findChild<QLineEdit *>(QStringLiteral("modbusRequest"));
    auto *editor = dialog.findChild<ModbusCommandEditor *>();
    QVERIFY(request && editor);
    auto *op = editor->findChild<QComboBox *>(QStringLiteral("modbusOp"));
    QCOMPARE(op->currentData().toString(), QStringLiteral("R03"));
    op->setCurrentIndex(op->findData(QStringLiteral("W06")));
    auto *value = editor->findChild<QLineEdit *>(QStringLiteral("modbusValue"));
    value->setText(QStringLiteral("${SPEED}"));
    QCOMPARE(request->text(), QStringLiteral("W06 40001 ${SPEED}"));
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().modbusRequest, QStringLiteral("W06 40001 ${SPEED}"));
    request->clear();
    QTest::keyClicks(request, QStringLiteral("R04 30002 3"));
    QCOMPARE(op->currentData().toString(), QStringLiteral("R04"));
    QCOMPARE(editor->findChild<QSpinBox *>(QStringLiteral("modbusCount"))->value(), 3);
    request->setText(QStringLiteral("READ 1"));
    QVERIFY(!okButton(&dialog)->isEnabled());
}

// 等待：改成按字节等，填了字节才能确定
void TestAutomationUi::waitForBytes()
{
    Step step;
    step.type = Step::Type::Wait;
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {});
    auto *kind = dialog.findChild<QComboBox *>(QStringLiteral("waitKind"));
    auto *bytes = dialog.findChild<QLineEdit *>(QStringLiteral("waitBytes"));
    QVERIFY(kind && bytes);
    kind->setCurrentIndex(1);
    QVERIFY(!okButton(&dialog)->isEnabled());
    bytes->setText(QStringLiteral("79 | 1F"));
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().bytes, QStringLiteral("79 | 1F"));
    // 写错了不能确定
    bytes->setText(QStringLiteral("7"));
    bytes->setText(QStringLiteral("XYZ"));
    QVERIFY(!okButton(&dialog)->isEnabled());
}

// 组合条件：「＋ 添加条件」加一个判断变量的条件，选「任一满足」；带组合条件的步骤打开后原样保留
void TestAutomationUi::conditionGroupForm()
{
    Step step;
    step.type = Step::Type::If;
    step.variable = QStringLiteral("V");
    step.condition.op = Automation::Condition::Op::Greater;
    step.condition.expected = QStringLiteral("3");
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {{"V", "1"}, {"MODE", "auto"}});
    auto *add = dialog.findChild<QToolButton *>(QStringLiteral("addCheck"));
    auto *mode = dialog.findChild<QComboBox *>(QStringLiteral("checkGroupMode"));
    QVERIFY(add && mode);
    add->click();
    auto *source = dialog.findChild<QComboBox *>(QStringLiteral("checkGroupSource"));
    auto *variable = dialog.findChild<QComboBox *>(QStringLiteral("checkGroupVariable"));
    QVERIFY(source && variable);
    source->setCurrentIndex(1);
    variable->setCurrentText(QString());
    QVERIFY(!okButton(&dialog)->isEnabled());  // 判断变量却没选变量
    variable->setCurrentText(QStringLiteral("MODE"));
    mode->setCurrentIndex(1);
    QVERIFY(okButton(&dialog)->isEnabled());
    Step result = dialog.step();
    QCOMPARE(result.moreChecks.size(), size_t(1));
    QCOMPARE(result.moreChecks[0].variable, QStringLiteral("MODE"));
    QVERIFY(result.anyCheck);

    // 再打开：条件和组合方式都在；删掉它就回到单个条件
    StepDialog again(result, {}, {}, nullptr, nullptr, {});
    QCOMPARE(again.findChild<QComboBox *>(QStringLiteral("checkGroupMode"))->currentIndex(), 1);
    QCOMPARE(again.step().moreChecks.size(), size_t(1));
    auto *remove = again.findChild<QToolButton *>(QStringLiteral("closeButton"));
    QVERIFY(remove);
    remove->click();
    QVERIFY(okButton(&again)->isEnabled());
    QVERIFY(again.step().moreChecks.empty());

    // 等待：没有「判断对象」(只看设备一行或通道)
    Step wait;
    wait.type = Step::Type::Wait;
    StepDialog waitDialog(wait, {}, {}, nullptr, nullptr, {});
    waitDialog.findChild<QToolButton *>(QStringLiteral("addCheck"))->click();
    QVERIFY(!waitDialog.findChild<QComboBox *>(QStringLiteral("checkGroupSource")));
    QCOMPARE(waitDialog.step().moreChecks.size(), size_t(1));
}

// 记录到表格：每行一列「列名 = 值」
void TestAutomationUi::recordColumns()
{
    Step step;
    step.type = Step::Type::Record;
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {});
    auto *file = dialog.findChild<QLineEdit *>(QStringLiteral("recordFile"));
    auto *columns = dialog.findChild<QPlainTextEdit *>(QStringLiteral("recordColumns"));
    QVERIFY(file && columns);
    file->setText(QStringLiteral("${BATCH}.csv"));
    columns->setPlainText(QStringLiteral("序列号 = ${SN}\n\n结果 = 通过"));
    QVERIFY(okButton(&dialog)->isEnabled());
    const Step result = dialog.step();
    QCOMPARE(result.file, QStringLiteral("${BATCH}.csv"));
    QCOMPARE(result.columns.size(), 2);
    QCOMPARE(result.columns.at(0).first, QStringLiteral("序列号"));
    QCOMPARE(result.columns.at(0).second, QStringLiteral("${SN}"));
    QCOMPARE(result.columns.at(1).second, QStringLiteral("通过"));
}

// 触发规则的组合条件：添加一个条件、选「任一满足」后保存；文字行和通道混用不能保存
void TestAutomationUi::ruleConditionGroup()
{
    Flow flow;
    flow.id = QStringLiteral("F");
    Rule rule;
    rule.id = QStringLiteral("r1");
    rule.condition.op = Automation::Condition::Op::Contains;
    rule.condition.expected = QStringLiteral("ERR");
    Rule saved;
    RuleDialog dialog(rule, {flow}, [&](const Rule &r) {
        saved = r;
        return QStringList();
    });
    auto *save = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    dialog.findChild<QToolButton *>(QStringLiteral("addCheck"))->click();
    dialog.findChild<QComboBox *>(QStringLiteral("checkGroupMode"))->setCurrentIndex(1);
    QVERIFY(save->isEnabled());
    const QList<QComboBox *> modes = dialog.findChildren<QComboBox *>(QStringLiteral("matchMode"));
    QCOMPARE(modes.size(), 2);
    selectData(modes.at(1), QStringLiteral("channel"));
    QVERIFY(!save->isEnabled());  // 第一个看文字行，第二个看通道
    selectData(modes.at(1), QStringLiteral("whole_line"));
    QVERIFY(save->isEnabled());
    save->click();
    QCOMPARE(saved.moreChecks.size(), size_t(1));
    QVERIFY(saved.anyCheck);
}

// 触发规则：定时(秒 → intervalMs)、收到字节
void TestAutomationUi::ruleTimerAndBytes()
{
    Flow flow;
    flow.id = QStringLiteral("Heartbeat");
    Rule saved;
    int calls = 0;
    Rule rule;
    rule.id = QStringLiteral("r1");
    rule.name = QStringLiteral("心跳");
    RuleDialog dialog(rule, {flow}, [&](const Rule &r) {
        saved = r;
        ++calls;
        return QStringList();
    });
    auto *source = dialog.findChild<QComboBox *>(QStringLiteral("ruleSource"));
    auto *interval = dialog.findChild<QSpinBox *>(QStringLiteral("ruleInterval"));
    auto *bytes = dialog.findChild<QLineEdit *>(QStringLiteral("ruleBytes"));
    QVERIFY(source && interval && bytes);
    auto *save = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);

    selectData(source, int(Rule::Source::Timer));
    interval->setValue(30);
    save->click();
    QCOMPARE(calls, 1);
    QCOMPARE(saved.source, Rule::Source::Timer);
    QCOMPARE(saved.intervalMs, 30000);
    QCOMPARE(saved.startFlow, QStringLiteral("Heartbeat"));

    selectData(source, int(Rule::Source::Bytes));
    QVERIFY(!save->isEnabled());  // 没填字节
    // 规则里不能解值(等到的字节在流程里是 ${TRIGGER_LINE})
    bytes->setText(QStringLiteral("AA 55 ${speed:i16le}"));
    QVERIFY(!save->isEnabled());
    bytes->setText(QStringLiteral("AA 55 ?? 00"));
    QVERIFY(save->isEnabled());
    save->click();
    QCOMPARE(calls, 2);
    QCOMPARE(saved.source, Rule::Source::Bytes);
    QCOMPARE(saved.bytes, QStringLiteral("AA 55 ?? 00"));
    QCOMPARE(saved.intervalMs, 0);
}

// 对话框里的检查没通过时它不会自己关：过一会儿强制关掉，测试报失败而不是一直卡住
static void closeLater()
{
    QTimer::singleShot(5000, qApp, [] {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
    });
}

static bool loadAskConfig(AutomationStore *store)
{
    QJsonObject variables;
    variables.insert("SN", QJsonObject{{"value", ""}, {"ask", true}, {"label", "序列号"}});
    variables.insert("MODEL", QJsonObject{{"value", "A"}, {"ask", true}, {"choices", QJsonArray{"A", "B"}}});
    variables.insert("VOLT", QJsonObject{{"value", 12}, {"ask", true}, {"min", 0}, {"max", 24}});
    const QJsonArray steps{QJsonObject{{"type", "log"}, {"message", "${SN} ${MODEL} ${VOLT}"}}};
    const QJsonObject config{{"variables", variables},
                             {"flows", QJsonArray{QJsonObject{{"id", "Main"}, {"steps", steps}}}}};
    QStringList errors;
    return store->load(config, nullptr, &errors);
}

// 运行前询问：填好点「运行」，值写回配置
void TestAutomationUi::variablePromptFillsValues()
{
    AutomationStore store;
    QVERIFY(loadAskConfig(&store));
    const QStringList names = store.askVariables(QStringLiteral("Main"));
    QCOMPARE(names, (QStringList{"MODEL", "SN", "VOLT"}));

    bool filled = false;
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        dialog->findChild<QLineEdit *>(QStringLiteral("ask_SN"))->setText(QStringLiteral("001"));
        dialog->findChild<QComboBox *>(QStringLiteral("ask_MODEL"))->setCurrentText(QStringLiteral("B"));
        dialog->findChild<QLineEdit *>(QStringLiteral("ask_VOLT"))->setText(QStringLiteral("5"));
        QPushButton *run = okButton(dialog);
        QVERIFY(run->isEnabled());
        filled = true;
        run->click();
    });
    QVERIFY(VariablePrompt::ask(nullptr, &store, QStringLiteral("Main"), names));
    QVERIFY(filled);
    QCOMPARE(store.variables().value("SN"), QStringLiteral("001"));
    QCOMPARE(store.variables().value("MODEL"), QStringLiteral("B"));
    QCOMPARE(store.variables().value("VOLT"), QStringLiteral("5"));
}

// 超出范围、不是数字：「运行」是灰的；取消就不运行，值不变
void TestAutomationUi::variablePromptRejectsInvalid()
{
    AutomationStore store;
    QVERIFY(loadAskConfig(&store));
    bool checked = false;
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto *volt = dialog->findChild<QLineEdit *>(QStringLiteral("ask_VOLT"));
        QPushButton *run = okButton(dialog);
        volt->setText(QStringLiteral("30"));
        QVERIFY(!run->isEnabled());
        volt->setText(QStringLiteral("abc"));
        QVERIFY(!run->isEnabled());
        volt->setText(QStringLiteral("24"));
        QVERIFY(run->isEnabled());
        checked = true;
        dialog->reject();
    });
    QVERIFY(!VariablePrompt::ask(nullptr, &store, QStringLiteral("Main"), {"VOLT"}));
    QVERIFY(checked);
    QCOMPARE(store.variables().value("VOLT"), QStringLiteral("12"));
}

void TestAutomationUi::variablePromptUpdatesScriptChoices()
{
    AutomationStore store;
    const QJsonObject variables{{"CUSTOMER", "A"}, {"FOLDER", "A/Flash"}, {"OTHER", "default"}};
    const QJsonObject inputs{{"CUSTOMER", QJsonObject()},
                             {"FOLDER", QJsonObject{{"choicesScript", "return [{label: 'Flash', value: ctx.var('CUSTOMER') + '/Flash'}];"}}},
                             {"OTHER", QJsonObject{{"choicesScript", "return ['default'];"}, {"allowCustom", true}}}};
    const QJsonArray flows{QJsonObject{{"id", "F"}, {"runInputs", inputs}, {"steps", QJsonArray()}}};
    QStringList errors;
    QVERIFY2(store.load(QJsonObject{{"variables", variables}, {"flows", flows}}, nullptr, &errors), qPrintable(errors.join('\n')));
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto *customer = dialog->findChild<QLineEdit *>(QStringLiteral("ask_CUSTOMER"));
        auto *folder = dialog->findChild<QComboBox *>(QStringLiteral("ask_FOLDER"));
        auto *other = dialog->findChild<QComboBox *>(QStringLiteral("ask_OTHER"));
        QVERIFY(customer && folder && other && other->isEditable());
        QCOMPARE(folder->currentText(), QStringLiteral("Flash"));
        customer->setText(QStringLiteral("B"));
        QTRY_VERIFY(folder->findData(QStringLiteral("B/Flash")) >= 0);
        QVERIFY(!okButton(dialog)->isEnabled());
        folder->setCurrentIndex(folder->findData(QStringLiteral("B/Flash")));
        other->setEditText(QStringLiteral("custom"));
        QTRY_VERIFY(okButton(dialog)->isEnabled());
        okButton(dialog)->click();
    });
    QVERIFY(VariablePrompt::ask(nullptr, &store, QStringLiteral("F"), store.askVariables("F"), "F"));
    QCOMPARE(store.variables().value("FOLDER"), QStringLiteral("B/Flash"));
    QCOMPARE(store.variables().value("OTHER"), QStringLiteral("custom"));
}

void TestAutomationUi::flowEditorShowsReferencedGlobals()
{
    Flow flow;
    flow.id = QStringLiteral("FolderCrcTag");
    flow.locals.append({QStringLiteral("LOCAL"), QStringLiteral("local")});
    Step repeat;
    repeat.type = Step::Type::Repeat;
    repeat.forEach = true;
    repeat.forEachFolder = QStringLiteral("${CRC_FOLDER}");
    Step log;
    log.type = Step::Type::Log;
    log.message = QStringLiteral("${CRC_MODEL} ${LOCAL}");
    repeat.repeatSteps.push_back(log);
    flow.steps.push_back(repeat);

    FlowDialog editor(flow, {flow}, nullptr, nullptr,
                      {{"CRC_FOLDER", "客户E方程序"}, {"CRC_MODEL", "CRC-16/XMODEM"},
                       {"LOCAL", "shadowed"}, {"UNUSED", "unused"}},
                      [](const Flow &) { return QStringList{}; });
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    auto *folder = editor.findChild<QPushButton *>(QStringLiteral("globalDetails_CRC_FOLDER"));
    auto *model = editor.findChild<QPushButton *>(QStringLiteral("globalDetails_CRC_MODEL"));
    QVERIFY(folder && folder->isVisible());
    QVERIFY(model && model->isVisible());
    QVERIFY(!editor.findChild<QPushButton *>(QStringLiteral("globalDetails_LOCAL")));
    QVERIFY(!editor.findChild<QPushButton *>(QStringLiteral("globalDetails_UNUSED")));
    QVERIFY(folder->parentWidget()->findChildren<QLineEdit *>().isEmpty());
    QVERIFY(!editor.findChild<QToolButton *>(QStringLiteral("editRunInput_CRC_FOLDER")));
}

void TestAutomationUi::flowEditorUsesVariableChoices()
{
    FileStore files;
    const QString root = files.addFolder(QStringLiteral("客户A"));
    const QString firmware = files.addFolder(QStringLiteral("固件"), root);
    setChoiceSourceFiles(&files);
    const auto resetFiles = qScopeGuard([] { setChoiceSourceFiles(nullptr); });

    Flow flow;
    flow.id = QStringLiteral("Tag");
    Step log;
    log.type = Step::Type::Log;
    log.message = QStringLiteral("${CRC_FOLDER} ${MODEL}");
    flow.steps.push_back(log);
    flow.runInputs.emplace();
    VariableInput modelInput;
    modelInput.choicesScript = QStringLiteral("return [{ label: 'Selected folder', value: 'model-' + ctx.var('CRC_FOLDER') }];");
    flow.runInputs->insert(QStringLiteral("MODEL"), modelInput);
    QJsonObject config{{"variables", QJsonObject{{"CRC_FOLDER", QJsonObject{{"choicesFrom", "fileFolders"},
                                                                          {"value", root}}},
                                               {"MODEL", QStringLiteral("model-") + root}}},
                       {"flows", QJsonArray{flow.toJson()}}};
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join(QLatin1Char('\n'))));
    FlowDialog editor(flow, store.flows(), nullptr, &files, store.variables(), [&](const Flow &edited) {
        AutomationStore::mergeDeclarations(config, edited.variables, AutomationStore::DeclarationMerge::ValuesAndChoices);
        return QStringList{};
    }, nullptr, &store);
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    auto *details = editor.findChild<QPushButton *>(QStringLiteral("globalDetails_CRC_FOLDER"));
    QVERIFY(details);
    bool showsLegacySource = false;
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        showsLegacySource = dialog->informativeText().contains(QStringLiteral("文件区的文件夹"));
        dialog->done(QMessageBox::Close);
    });
    details->click();
    QVERIFY(showsLegacySource);

    auto *edit = editor.findChild<QToolButton *>(QStringLiteral("editGlobal_CRC_FOLDER"));
    QVERIFY(edit);
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog && dialog != &editor);
        auto *folder = dialog->findChild<QLineEdit *>(QStringLiteral("globalInitialValue"));
        QVERIFY(folder && !folder->actions().isEmpty());
        folder->actions().first()->trigger();
        auto *menu = folder->findChild<FolderMenu *>(QStringLiteral("variableChoicesMenu"));
        QVERIFY(menu);
        QCOMPARE(menu->actions().size(), 1);
        auto *sub = menu->actions().first()->menu();
        QVERIFY(sub && !sub->actions().isEmpty());
        sub->actions().first()->trigger();
        menu->close();
        QCOMPARE(folder->text(), firmware);
        okButton(dialog)->click();
    });
    edit->click();
    QCOMPARE(store.variables().value(QStringLiteral("CRC_FOLDER")), root);
    auto *save = editor.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(save);
    save->click();
    const auto globals = config.value("variables").toObject();
    QCOMPARE(globals.value("CRC_FOLDER").toObject().value("value").toString(), firmware);
    QCOMPARE(globals.value("CRC_FOLDER").toObject().value("choicesFrom").toString(), QStringLiteral("fileFolders"));
    QCOMPARE(globals.value("MODEL").toString(), QStringLiteral("model-") + root);
}

void TestAutomationUi::flowEditorCreatesGlobalVariable()
{
    Flow flow;
    flow.id = QStringLiteral("Tag");
    flow.runInputs.emplace();
    QJsonObject config{{"variables", QJsonObject{{"EXISTING", "kept"}}}};
    FlowDialog editor(flow, {flow}, nullptr, nullptr, {{"EXISTING", "kept"}}, [&](const Flow &edited) {
        AutomationStore::mergeDeclarations(config, edited.variables, AutomationStore::DeclarationMerge::ValuesAndChoices);
        return QStringList{};
    });
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    auto *add = editor.findChild<QPushButton *>(QStringLiteral("addGlobalButton"));
    QVERIFY(add && add->isVisible());

    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog && dialog != &editor);
        auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("globalName"));
        auto *folders = dialog->findChild<QAction *>(QStringLiteral("ctx.files.folders()"));
        auto *value = dialog->findChild<QLineEdit *>(QStringLiteral("globalInitialValue"));
        QVERIFY(name && folders && value && okButton(dialog));
        auto *matchCase = dialog->findChild<QCheckBox *>(QStringLiteral("globalCaseSensitive"));
        QVERIFY(matchCase && matchCase->isChecked());
        matchCase->click();
        QVERIFY(!dialog->findChild<QComboBox *>(QStringLiteral("globalInputType")));
        name->setText(QStringLiteral("EXISTING"));
        okButton(dialog)->click();
        QVERIFY(dialog->isVisible());
        name->setText(QStringLiteral("CRC_FOLDER"));
        folders->trigger();
        value->setText(QStringLiteral("客户A/固件"));
        okButton(dialog)->click();
    });
    add->click();
    auto *row = editor.findChild<QPushButton *>(QStringLiteral("globalDetails_CRC_FOLDER"));
    QVERIFY(row);
    QTRY_VERIFY(row->isVisible());
    auto *type = editor.findChild<QToolButton *>(QStringLiteral("editGlobal_CRC_FOLDER"));
    QVERIFY(type);
    QVERIFY(type->text().isEmpty());
    QVERIFY(!config.value("variables").toObject().contains("CRC_FOLDER"));

    auto *codeTab = editor.findChild<QPushButton *>(QStringLiteral("flowCodeTab"));
    auto *code = editor.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    QVERIFY(codeTab && code);
    codeTab->click();
    QVERIFY(code->toPlainText().contains(QStringLiteral("var CRC_FOLDER = \"客户A/固件\" choices(file_folders) nocase")));
    auto *save = editor.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(save);
    save->click();
    const auto globals = config.value("variables").toObject();
    QCOMPARE(globals.value("CRC_FOLDER").toObject().value("caseSensitive"), QJsonValue(false));
    QCOMPARE(globals.value("CRC_FOLDER").toObject().value("value").toString(), QStringLiteral("客户A/固件"));
    QCOMPARE(globals.value("CRC_FOLDER").toObject().value("choicesFrom").toString(), QStringLiteral("fileFolders"));
    QCOMPARE(globals.value("EXISTING").toString(), QStringLiteral("kept"));
}

void TestAutomationUi::flowEditorChangesGlobalInputType()
{
    Flow flow;
    flow.id = QStringLiteral("Edit");
    flow.runInputs.emplace();
    flow.runInputs->insert(QStringLiteral("FOLDER"), VariableInput{});
    QJsonObject config{{"variables", QJsonObject{{"FOLDER", QJsonObject{{"value", "客户A"},
                                                                       {"choicesFrom", "fileFolders"},
                                                                       {"caseSensitive", false},
                                                                       {"label", "目标目录"}}}}},
                       {"flows", QJsonArray{flow.toJson()}}};
    AutomationStore store;
    QStringList errors;
    QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join(QLatin1Char('\n'))));
    FlowDialog editor(flow, store.flows(), nullptr, nullptr, store.variables(), [&](const Flow &edited) {
        AutomationStore::mergeDeclarations(config, edited.variables, AutomationStore::DeclarationMerge::ValuesAndChoices);
        return QStringList{};
    }, nullptr, &store);
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    auto *type = editor.findChild<QToolButton *>(QStringLiteral("editGlobal_FOLDER"));
    QVERIFY(type);
    QVERIFY(type->text().isEmpty());
    QVERIFY(type->parentWidget()->findChildren<QLineEdit *>().isEmpty());

    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog && dialog != &editor);
        auto *script = dialog->findChild<QPlainTextEdit *>(QStringLiteral("variableChoicesScript"));
        QVERIFY(script && okButton(dialog));
        auto *matchCase = dialog->findChild<QCheckBox *>(QStringLiteral("globalCaseSensitive"));
        QVERIFY(matchCase && !matchCase->isChecked());
        matchCase->click();
        QCOMPARE(script->toPlainText(), QStringLiteral("return ctx.files.folders();"));
        script->clear();
        okButton(dialog)->click();
    });
    type->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    type = editor.findChild<QToolButton *>(QStringLiteral("editGlobal_FOLDER"));
    QVERIFY(type);
    QVERIFY(type->text().isEmpty());
    QVERIFY(type->parentWidget()->findChildren<QLineEdit *>().isEmpty());
    auto *save = editor.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(save);
    save->click();
    const auto variable = config.value("variables").toObject().value("FOLDER").toObject();
    QVERIFY(!variable.contains("choicesFrom"));
    QVERIFY(!variable.contains("caseSensitive"));
    QCOMPARE(variable.value("label").toString(), QStringLiteral("目标目录"));
    QCOMPARE(variable.value("value").toString(), QStringLiteral("客户A"));
}

void TestAutomationUi::flowEditorFiltersFoldersWithGlobalExpression()
{
    FileStore files;
    const auto customer = files.addFolder(QStringLiteral("客户A"));
    const auto firmware = files.addFolder(QStringLiteral("固件"), customer);
    const auto other = files.addFolder(QStringLiteral("客户B"));
    files.addFolder(QStringLiteral("固件"), other);
    setChoiceSourceFiles(&files);
    const auto resetFiles = qScopeGuard([] { setChoiceSourceFiles(nullptr); });

    for (const QString &folder : {customer, other}) {
        FileEntry entry;
        entry.name = QStringLiteral("Flash.bin");
        entry.folder = folder;
        entry.tags = {folder == customer ? QStringLiteral("75EF") : QStringLiteral("ABCD")};
        files.add(entry);
        entry.name = QStringLiteral("EEPROM.bin");
        entry.tags = {QStringLiteral("D04E")};
        files.add(entry);
    }
    VariableInput metadata;
    metadata.choicesScript = QStringLiteral(
        "return [ctx.files.folderInfo(ctx.var('ROOT')).type, ctx.files.extensions()[0], "
        "ctx.var('MISSING', 'fallback'), ctx.vars().ROOT, typeof ctx.time.now(), "
        "typeof ctx.system.platform(), Array.isArray(ctx.serial.ports())];");
    const auto info = resolveVariableChoices(metadata, {{"ROOT", customer}});
    QVERIFY2(info.choiceError.isEmpty(), qPrintable(info.choiceError));
    QCOMPARE(info.choices, QStringList({"normal", ".bin", "fallback", customer, "number", "string", "true"}));

    VariableInput tags;
    tags.choicesScript = QStringLiteral("return ctx.files.list(ctx.var('CRC_FOLDER'))"
                                        ".filter(f => f.name.includes('Flash')).flatMap(f => f.tags);");
    auto result = resolveVariableChoices(tags, {{"CRC_FOLDER", customer}});
    QVERIFY2(result.choiceError.isEmpty(), qPrintable(result.choiceError));
    QCOMPARE(result.choices, QStringList{"75EF"});
    QCOMPARE(result.choiceDependencies, QStringList{"CRC_FOLDER"});
    QCOMPARE(resolveVariableChoices(tags, {{"CRC_FOLDER", other}}).choices, QStringList{"ABCD"});
    tags.choicesScript = QStringLiteral("return ctx.files.tags();");
    QCOMPARE(resolveVariableChoices(tags, {}).choices, QStringList({"75EF", "D04E", "ABCD"}));
    tags.choicesScript = QStringLiteral("return ctx.files.findByTag('D04E').map(f => f.folder);");
    QCOMPARE(resolveVariableChoices(tags, {}).choices, QStringList({customer, other}));

    Flow flow;
    flow.id = QStringLiteral("FilterFolders");
    flow.runInputs.emplace();
    QJsonObject config{{"variables", QJsonObject{{"CUSTOMER_FOLDER", customer}}}};
    FlowDialog editor(flow, {flow}, nullptr, &files, {{"CUSTOMER_FOLDER", customer}}, [&](const Flow &edited) {
        AutomationStore::mergeDeclarations(config, edited.variables, AutomationStore::DeclarationMerge::ValuesAndChoices);
        return QStringList{};
    });
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    const auto expression = QStringLiteral("const root = ctx.var('CUSTOMER_FOLDER');\n"
                                           "return ctx.files.folders().filter(path => path.startsWith(root + '/'));");
    auto *add = editor.findChild<QPushButton *>(QStringLiteral("addGlobalButton"));
    QVERIFY(add);
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog && dialog != &editor);
        auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("globalName"));
        auto *folders = dialog->findChild<QAction *>(QStringLiteral("ctx.files.folders()"));
        auto *script = dialog->findChild<QPlainTextEdit *>(QStringLiteral("variableChoicesScript"));
        auto *preview = dialog->findChild<QPushButton *>(QStringLiteral("previewVariableChoices"));
        auto *table = dialog->findChild<QTableWidget *>(QStringLiteral("variableChoicePreviewList"));
        QVERIFY(name && folders && script && preview && table && okButton(dialog));
        name->setText(QStringLiteral("CRC_FOLDER"));
        for (const auto &api : choiceApis()) {
            auto *action = dialog->findChild<QAction *>(api.call);
            QVERIFY2(action, qPrintable(api.call));
            QCOMPARE(action->text(), api.title);
            const auto path = api.call.section('(', 0, 0);
            QCOMPARE(action->data().toString(), path.section('.', -1) + "()");
            QVERIFY(action->toolTip().contains(path + '(' + api.parameters + ')'));
            QVERIFY(action->toolTip().contains(api.resultType));
            QVERIFY(action->toolTip().contains(api.example));
        }
        auto *fileMenu = qobject_cast<QMenu *>(folders->parent());
        QVERIFY(fileMenu);
        QCOMPARE(fileMenu->title(), QStringLiteral("文件系统"));
        QCOMPARE(fileMenu->menuAction()->data().toString(), QStringLiteral("ctx.files"));
        auto *completer = script->findChild<QCompleter *>();
        QVERIFY(completer);
        script->setFocus();
        QTRY_VERIFY(script->hasFocus());
        QTest::keyClicks(script, "return ctx.files.t");
        QCOMPARE(completer->currentCompletion(), QStringLiteral("ctx.files.tags()"));
        QTest::keyClick(completer->popup(), Qt::Key_Return);
        QTRY_COMPARE(script->toPlainText(), QStringLiteral("return ctx.files.tags()"));
        script->clear();
        folders->trigger();
        QCOMPARE(script->toPlainText(), QStringLiteral("return ctx.files.folders();"));
        script->setPlainText(QStringLiteral("return 42;"));
        okButton(dialog)->click();
        QVERIFY(dialog->isVisible());

        script->setPlainText(expression);
        preview->click();
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 1)->text(), firmware);
        auto *value = dialog->findChild<QLineEdit *>(QStringLiteral("globalInitialValue"));
        QVERIFY(value);
        QTRY_VERIFY(value->isVisible());
        QVERIFY(!value->actions().isEmpty());
        value->actions().first()->trigger();
        auto *menu = value->findChild<FolderMenu *>(QStringLiteral("variableChoicesMenu"));
        QVERIFY(menu);
        QCOMPARE(menu->actions().size(), 1);
        auto *branch = menu->actions().first()->menu();
        QVERIFY(branch);
        QCOMPARE(branch->actions().size(), 1);
        branch->actions().first()->trigger();
        menu->close();
        QCOMPARE(value->text(), firmware);
        okButton(dialog)->click();
    });
    add->click();
    auto *codeTab = editor.findChild<QPushButton *>(QStringLiteral("flowCodeTab"));
    auto *code = editor.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    QVERIFY(codeTab && code);
    codeTab->click();
    QVERIFY(code->toPlainText().contains(QStringLiteral(" choices_js ")));
    auto *save = editor.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(save);
    save->click();
    const auto stored = config.value("variables").toObject().value("CRC_FOLDER").toObject();
    QCOMPARE(stored.value("value").toString(), firmware);
    QCOMPARE(stored.value("choicesScript").toString(), expression);
}

void TestAutomationUi::flowEditorSavesRunInputs()
{
    Flow flow;
    flow.id = QStringLiteral("Tag");
    flow.runInputs.emplace();
    flow.runInputs->insert(QStringLiteral("CRC_FOLDER"), VariableInput{});
    Flow saved;
    FlowDialog editor(flow, {flow}, nullptr, nullptr, {{"CRC_FOLDER", "firmware"}}, [&](const Flow &edited) {
        saved = edited;
        return QStringList{};
    });
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    auto *edit = editor.findChild<QToolButton *>(QStringLiteral("editRunInput_CRC_FOLDER"));
    QVERIFY(edit);
    bool filled = false;
    closeLater();
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog && dialog != &editor);
        auto *script = dialog->findChild<QPlainTextEdit *>(QStringLiteral("variableChoicesScript"));
        QVERIFY(script);
        script->setPlainText(QStringLiteral("return [{label: 'Folder', value: 'firmware'}];"));
        filled = true;
        okButton(dialog)->click();
    });
    edit->click();
    QVERIFY(filled);
    const auto buttons = editor.findChildren<QDialogButtonBox *>();
    QVERIFY(!buttons.isEmpty());
    auto *save = buttons.first()->button(QDialogButtonBox::Save);
    QVERIFY(save);
    save->click();
    QVERIFY(saved.runInputs);
    QVERIFY(saved.runInputs->value("CRC_FOLDER").choicesScript.contains(QStringLiteral("Folder")));
    QVERIFY(saved.variables.isEmpty());
}

void TestAutomationUi::folderChoicesKeepTheirHierarchy()
{
    FolderMenu folders;
    const QString first = QStringLiteral("客户E方程序");
    const QString deeper = QStringLiteral("测试/客户E方程序/固件");
    folders.addFolders({first, first + QStringLiteral("/驱动"), deeper},
                       {{deeper, QStringLiteral("主控固件")}}, first);
    QCOMPARE(folders.actions().size(), 2);

    QAction *client = folders.actions().at(0);
    QCOMPARE(client->text(), first);
    QVERIFY(client->menu() && client->isChecked());
    QCOMPARE(client->menu()->actions().size(), 1);
    QCOMPARE(client->menu()->actions().first()->text(), QStringLiteral("驱动"));

    QAction *test = folders.actions().at(1);
    QCOMPARE(test->text(), QStringLiteral("测试"));
    QVERIFY(test->menu() && !test->data().isValid());
    const auto branch = test->menu()->actions();
    QCOMPARE(branch.size(), 1);
    QCOMPARE(branch.first()->text(), first);
    QVERIFY(branch.first()->menu() && !branch.first()->data().isValid());
    const auto options = branch.first()->menu()->actions();
    QCOMPARE(options.size(), 1);
    QCOMPARE(options.first()->text(), QStringLiteral("主控固件"));
    QSignalSpy picked(&folders, &FolderMenu::folderPicked);
    options.first()->trigger();
    QCOMPARE(picked.size(), 1);
    QCOMPARE(picked.first().first().toString(), deeper);

    folders.popup(QPoint(0, 0));
    QTRY_VERIFY(folders.isVisible());
    QTest::mouseClick(&folders, Qt::LeftButton, Qt::NoModifier, folders.actionGeometry(client).center());
    QCOMPARE(picked.size(), 2);
    QCOMPARE(picked.last().first().toString(), first);
    QVERIFY(!folders.isVisible());

    folders.popup(QPoint(0, 0));
    QTRY_VERIFY(folders.isVisible());
    folders.setActiveAction(client);
    QTest::keyClick(&folders, Qt::Key_Return);
    QCOMPARE(picked.size(), 3);
    QCOMPARE(picked.last().first().toString(), first);
    QVERIFY(!folders.isVisible());
}

// 调用子流程：选中有参数的子流程后，动态列出参数输入框并写入 callArgs
void TestAutomationUi::callStepParameters()
{
    Flow sub;
    sub.id = QStringLiteral("Upgrade");
    sub.name = QStringLiteral("通用升级");
    sub.params = {{QStringLiteral("CMD"), QStringLiteral("f")}, {QStringLiteral("TARGET"), QString()}};

    Step step;
    step.type = Step::Type::Call;
    step.flow = sub.id;
    const Variables vars{{QStringLiteral("EEPROM_TARGET"), QStringLiteral("0x1234")}};
    StepDialog dialog(step, {sub}, QStringLiteral("Main"), nullptr, nullptr, vars);
    auto *cmdEdit = dialog.findChild<QLineEdit *>(QStringLiteral("callArg_CMD"));
    auto *targetEdit = dialog.findChild<QLineEdit *>(QStringLiteral("callArg_TARGET"));
    auto *saveAsEdit = dialog.findChild<QLineEdit *>(QStringLiteral("callSaveAs"));
    QVERIFY(cmdEdit && targetEdit && saveAsEdit);
    cmdEdit->setText(QStringLiteral("e"));
    targetEdit->setText(QStringLiteral("${EEPROM_TARGET}"));
    saveAsEdit->setText(QStringLiteral("RET_CRC"));
    QVERIFY(okButton(&dialog)->isEnabled());

    const Step result = dialog.step();
    QCOMPARE(result.flow, QStringLiteral("Upgrade"));
    QCOMPARE(result.saveAs, QStringLiteral("RET_CRC"));
    QCOMPARE(result.callArgs.size(), 2);
    QCOMPARE(result.callArgs.at(0), qMakePair(QStringLiteral("CMD"), QStringLiteral("e")));
    QCOMPARE(result.callArgs.at(1), qMakePair(QStringLiteral("TARGET"), QStringLiteral("${EEPROM_TARGET}")));
}

// 表达式等待、while 表达式循环、带返回值的返回步骤界面测试
void TestAutomationUi::exprWhileAndReturnUi()
{
    Step waitStep;
    waitStep.type = Step::Type::Wait;
    StepDialog waitDlg(waitStep, {}, {}, nullptr, nullptr, {});
    auto *kind = waitDlg.findChild<QComboBox *>(QStringLiteral("waitKind"));
    auto *waitExpr = waitDlg.findChild<QLineEdit *>(QStringLiteral("stepExpr"));
    QVERIFY(kind && waitExpr);
    kind->setCurrentIndex(2);
    QVERIFY(!okButton(&waitDlg)->isEnabled());
    waitExpr->setText(QStringLiteral("line.includes(\"OK\") || line.includes(\"ERR\")"));
    QVERIFY(okButton(&waitDlg)->isEnabled());
    QCOMPARE(waitDlg.step().expression, QStringLiteral("line.includes(\"OK\") || line.includes(\"ERR\")"));

    Step repStep;
    repStep.type = Step::Type::Repeat;
    StepDialog repDlg(repStep, {}, {}, nullptr, nullptr, {});
    auto *mode = repDlg.findChild<QComboBox *>(QStringLiteral("repeatMode"));
    auto *src = repDlg.findChild<QComboBox *>(QStringLiteral("checkSource"));
    auto *repExpr = repDlg.findChild<QLineEdit *>(QStringLiteral("stepExpr"));
    QVERIFY(mode && src && repExpr);
    mode->setCurrentIndex(2);
    src->setCurrentIndex(2);
    repExpr->setText(QStringLiteral("RETRY < 3"));
    QVERIFY(okButton(&repDlg)->isEnabled());
    QVERIFY(repDlg.step().whileMode);
    QCOMPARE(repDlg.step().expression, QStringLiteral("RETRY < 3"));

    Step retStep;
    retStep.type = Step::Type::Return;
    StepDialog retDlg(retStep, {}, {}, nullptr, nullptr, {});
    auto *retVal = retDlg.findChild<QLineEdit *>(QStringLiteral("returnValue"));
    QVERIFY(retVal);
    retVal->setText(QStringLiteral("${CRC}"));
    QVERIFY(okButton(&retDlg)->isEnabled());
    QCOMPARE(retDlg.step().value, QStringLiteral("${CRC}"));
}

// 流程对话框：图形步骤与代码视图 1:1 双向同步、语法错误标红阻止切回、保存同步生效
void TestAutomationUi::flowDialogVisualCodeSync()
{
    Flow sub;
    sub.id = QStringLiteral("Sub");
    sub.name = QStringLiteral("子流程");
    sub.params = {{QStringLiteral("A"), QString()}};

    Flow flow;
    flow.id = QStringLiteral("Upgrade");
    flow.name = QStringLiteral("固件升级");

    Flow saved;
    int applyCount = 0;
    FlowDialog dialog(flow, {flow, sub}, nullptr, nullptr, {}, [&](const Flow &f) {
        saved = f;
        ++applyCount;
        return QStringList();
    });

    auto *visualTab = dialog.findChild<QPushButton *>(QStringLiteral("flowVisualTab"));
    auto *codeTab = dialog.findChild<QPushButton *>(QStringLiteral("flowCodeTab"));
    auto *editor = dialog.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    QVERIFY(visualTab && codeTab && editor);
    QVERIFY(visualTab->isChecked());

    // 切到代码视图
    codeTab->click();
    QVERIFY(codeTab->isChecked());
    QVERIFY(editor->toPlainText().contains(QStringLiteral("flow Upgrade \"固件升级\"")));

    // 写入错误语法，切回图形视图应被拦下并标出错行
    editor->setPlainText(QStringLiteral("flow Upgrade \"固件升级\" {\n  unknown_cmd 123\n}\n"));
    visualTab->click();
    QVERIFY(codeTab->isChecked());
    QVERIFY(!visualTab->isChecked());
    QVERIFY(editor->errorLine() > 0);

    // 写回合法代码，含参数列表 / local / send / wait / if / call(args)
    editor->setPlainText(QStringLiteral(
        "flow Upgrade \"通用升级\" (CMD = \"f\", TARGET) {\n"
        "  local CRC = \"\"\n"
        "  send \"${CMD}\"\n"
        "  CRC = wait regex(\"CRC=([0-9a-f]+)\") exists timeout 3000ms\n"
        "  if var CRC != \"${TARGET}\" {\n"
        "    call Sub(A=\"${CRC}\")\n"
        "  }\n"
        "}\n"));
    visualTab->click();
    QVERIFY(visualTab->isChecked());
    QCOMPARE(editor->errorLine(), 0);

    // 图形视图的顶部面板已同步出 param 与 local 输入框，改默认值后切回代码视图也应同步
    auto *cmdDefault = dialog.findChild<QLineEdit *>(QStringLiteral("paramDefault_CMD"));
    auto *crcLocal = dialog.findChild<QLineEdit *>(QStringLiteral("localValue_CRC"));
    QVERIFY(cmdDefault && crcLocal);
    QCOMPARE(cmdDefault->text(), QStringLiteral("f"));
    cmdDefault->setText(QStringLiteral("e"));
    emit cmdDefault->textEdited(QStringLiteral("e"));

    codeTab->click();
    QVERIFY(editor->toPlainText().contains(QStringLiteral("CMD = \"e\"")));

    auto *saveBtn = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(saveBtn);
    saveBtn->click();
    QCOMPARE(applyCount, 1);
    QCOMPARE(saved.id, QStringLiteral("Upgrade"));
    QCOMPARE(saved.name, QStringLiteral("通用升级"));
    QCOMPARE(saved.params.size(), 2);
    QCOMPARE(saved.params.at(0), qMakePair(QStringLiteral("CMD"), QStringLiteral("e")));
    QCOMPARE(saved.locals.size(), 1);
    QCOMPARE(saved.locals.at(0).first, QStringLiteral("CRC"));
    QCOMPARE(int(saved.steps.size()), 3);
    QCOMPARE(saved.steps.at(1).saveAs, QStringLiteral("CRC"));
    QCOMPARE(int(saved.steps.at(2).thenSteps.size()), 1);
    QCOMPARE(saved.steps.at(2).thenSteps.at(0).callArgs.at(0),
             qMakePair(QStringLiteral("A"), QStringLiteral("${CRC}")));
}

// 代码视图边写边检查：停止输入约半秒后标出出错的行和原因，改对后清除；检查不改图形视图
void TestAutomationUi::flowCodeLiveCheck()
{
    Flow flow;
    flow.id = QStringLiteral("Main");
    flow.name = QStringLiteral("主流程");
    Step log;
    log.type = Step::Type::Log;
    log.message = QStringLiteral("原来的步骤");
    flow.steps.push_back(log);
    FlowDialog dialog(flow, {flow}, nullptr, nullptr, {}, [](const Flow &) { return QStringList(); });
    auto *codeTab = dialog.findChild<QPushButton *>(QStringLiteral("flowCodeTab"));
    auto *editor = dialog.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    auto *error = dialog.findChild<QLabel *>(QStringLiteral("flowError"));
    QVERIFY(codeTab && editor && error);
    dialog.show();
    codeTab->click();
    QCOMPARE(editor->errorLine(), 0);

    // 第 3 行写错：刚输入时不打扰，停一会儿后标红第 3 行并显示原因
    editor->setPlainText(QStringLiteral("flow Main \"主流程\" {\n    log \"a\"\n    unknown_cmd 1\n}\n"));
    QCOMPARE(editor->errorLine(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(editor->errorLine(), 3, FlowDialog::kCodeCheckDelayMs * 4);
    QVERIFY(error->isVisible());
    QVERIFY(!error->text().isEmpty());

    // 改对了：标记和提示都清掉
    editor->setPlainText(QStringLiteral("flow Main \"主流程\" {\n    log \"a\"\n}\n"));
    QTRY_COMPARE_WITH_TIMEOUT(editor->errorLine(), 0, FlowDialog::kCodeCheckDelayMs * 4);
    QVERIFY(!error->isVisible());

    // 改了流程编号：规则和子流程按编号引用它，标在第 1 行
    editor->setPlainText(QStringLiteral("flow Other \"主流程\" {\n}\n"));
    QTRY_COMPARE_WITH_TIMEOUT(editor->errorLine(), 1, FlowDialog::kCodeCheckDelayMs * 4);
    QVERIFY(error->text().contains(QStringLiteral("Main")));

    // 连续输入时只在停下来以后检查一次：每次改动都重新计时
    editor->setPlainText(QStringLiteral("flow Main \"主流程\" {\n    bad\n}\n"));
    QTest::qWait(FlowDialog::kCodeCheckDelayMs / 2);
    editor->setPlainText(QStringLiteral("flow Main \"主流程\" {\n}\n"));
    QTest::qWait(FlowDialog::kCodeCheckDelayMs / 2 + 100);
    QCOMPARE(editor->errorLine(), 1);  // 上一次的检查结果还在，计时重新开始了，还没查新内容
    QTRY_COMPARE_WITH_TIMEOUT(editor->errorLine(), 0, FlowDialog::kCodeCheckDelayMs * 4);
}

// 在代码视图里直接保存：有错不保存、窗口不关；没错按代码保存。「格式化」整理缩进，有错时只标出错误
void TestAutomationUi::flowCodeSaveAndFormat()
{
    Flow flow;
    flow.id = QStringLiteral("Main");
    flow.name = QStringLiteral("主流程");
    Flow saved;
    int applyCount = 0;
    FlowDialog dialog(flow, {flow}, nullptr, nullptr, {}, [&](const Flow &f) {
        saved = f;
        ++applyCount;
        return QStringList();
    });
    auto *codeTab = dialog.findChild<QPushButton *>(QStringLiteral("flowCodeTab"));
    auto *editor = dialog.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    auto *format = dialog.findChild<QPushButton *>(QStringLiteral("flowCodeFormat"));
    auto *save = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(codeTab && editor && format && save);
    codeTab->click();

    // 格式化：缩进乱的整理好；有错时内容不动、标出错行
    editor->setPlainText(QStringLiteral("flow Main \"主流程\" {\nlog \"a\"\n        delay 100ms\n}\n"));
    format->click();
    QCOMPARE(editor->errorLine(), 0);
    QVERIFY2(editor->toPlainText().contains(QStringLiteral("\n    log \"a\"\n    delay 100ms\n")),
             qPrintable(editor->toPlainText()));
    const QString broken = QStringLiteral("flow Main \"主流程\" {\n    log \"a\"\n    oops\n}\n");
    editor->setPlainText(broken);
    format->click();
    QCOMPARE(editor->toPlainText(), broken);
    QCOMPARE(editor->errorLine(), 3);

    // 有错时保存：不交给 apply，窗口不关
    save->click();
    QCOMPARE(applyCount, 0);
    QCOMPARE(dialog.result(), int(QDialog::Rejected));

    // 改对后在代码视图里直接保存
    editor->setPlainText(QStringLiteral("flow Main \"新名字\" {\n    log \"done\"\n}\n"));
    save->click();
    QCOMPARE(applyCount, 1);
    QCOMPARE(saved.name, QStringLiteral("新名字"));
    QCOMPARE(int(saved.steps.size()), 1);
    QCOMPARE(saved.steps.at(0).message, QStringLiteral("done"));
    QCOMPARE(dialog.result(), int(QDialog::Accepted));

    // 已有的流程：编号不能改
    FlowDialog locked(flow, {flow}, nullptr, nullptr, {}, [&](const Flow &f) { saved = f; ++applyCount; return QStringList(); });
    locked.findChild<QPushButton *>(QStringLiteral("flowCodeTab"))->click();
    locked.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"))->setPlainText(QStringLiteral("flow Other {\n    log \"a\"\n}\n"));
    locked.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    QCOMPARE(applyCount, 1);

    // 新建的流程(还没保存过)：可以在代码视图里改编号，但不能和已有流程重名
    Flow fresh;
    fresh.id = QStringLiteral("flow1");
    FlowDialog created(fresh, {flow}, nullptr, nullptr, {}, [&](const Flow &f) { saved = f; ++applyCount; return QStringList(); });
    created.findChild<QPushButton *>(QStringLiteral("flowCodeTab"))->click();
    auto *freshEditor = created.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    auto *freshSave = created.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    freshEditor->setPlainText(QStringLiteral("flow Main {\n    log \"a\"\n}\n"));
    freshSave->click();
    QCOMPARE(applyCount, 1);
    QCOMPARE(freshEditor->errorLine(), 1);
    freshEditor->setPlainText(QStringLiteral("flow FolderCrcTag \"文件夹校验\" {\n    log \"a\"\n}\n"));
    freshSave->click();
    QCOMPARE(applyCount, 2);
    QCOMPARE(saved.id, QStringLiteral("FolderCrcTag"));

    // var 声明：切到图形视图再切回来还在，保存时交给 apply
    Flow declared;
    declared.id = QStringLiteral("flow2");
    declared.variables = {{QStringLiteral("CRC_MODEL"), QStringLiteral("CRC-32"), true, QString(), {}, QString()}};
    FlowDialog withVars(declared, {flow}, nullptr, nullptr, {}, [&](const Flow &f) { saved = f; ++applyCount; return QStringList(); });
    withVars.findChild<QPushButton *>(QStringLiteral("flowCodeTab"))->click();
    auto *varEditor = withVars.findChild<CodeEditor *>(QStringLiteral("flowCodeEditor"));
    QVERIFY2(varEditor->toPlainText().contains(QStringLiteral("var CRC_MODEL = \"CRC-32\" ask")), qPrintable(varEditor->toPlainText()));
    varEditor->setPlainText(QStringLiteral("flow flow2 {\n    var CRC_MODEL = \"CRC-8\"\n    var DIR = \"固件\" ask\n    log \"${DIR}\"\n}\n"));
    withVars.findChild<QPushButton *>(QStringLiteral("flowVisualTab"))->click();
    withVars.findChild<QPushButton *>(QStringLiteral("flowCodeTab"))->click();
    QVERIFY2(varEditor->toPlainText().contains(QStringLiteral("var DIR = \"固件\" ask")), qPrintable(varEditor->toPlainText()));
    withVars.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    QCOMPARE(saved.variables.size(), 2);
    QCOMPARE(saved.variables[0].value, QStringLiteral("CRC-8"));
}

// 代码视图高亮：substring 开头那个字符属于哪一类(不上色返回 -1)
static int kindAt(const QString &line, const QString &substring)
{
    const int pos = int(line.indexOf(substring));
    for (const FlowCodeHighlighter::Span &span : FlowCodeHighlighter::classify(line))
        if (pos >= span.start && pos < span.start + span.length)
            return int(span.kind);
    return -1;
}

void TestAutomationUi::flowCodeHighlight()
{
    using K = FlowCodeHighlighter::Kind;
    QString line = QStringLiteral("flow ReadVal \"读值\" (TAG, MODE=\"A\") {");
    QCOMPARE(kindAt(line, "flow"), int(K::Keyword));
    QCOMPARE(kindAt(line, "ReadVal"), int(K::Label));
    QCOMPARE(kindAt(line, "\"读值\""), int(K::String));
    QCOMPARE(kindAt(line, "TAG"), int(K::Variable));
    QCOMPARE(kindAt(line, "MODE"), int(K::Variable));

    line = QStringLiteral("    local RETRY = \"0\"");
    QCOMPARE(kindAt(line, "local"), int(K::Keyword));
    QCOMPARE(kindAt(line, "RETRY"), int(K::Variable));
    QCOMPARE(kindAt(line, "\"0\""), int(K::String));  // 引号里的是文本，不是数字

    line = QStringLiteral("    CRC = call ReadVal(TAG=\"CRC:\")");
    QCOMPARE(kindAt(line, "CRC ="), int(K::Variable));
    QCOMPARE(kindAt(line, "call"), int(K::Keyword));
    QCOMPARE(kindAt(line, "ReadVal"), int(K::Label));
    QCOMPARE(kindAt(line, "TAG"), int(K::Variable));
    QCOMPARE(kindAt(line, "\"CRC:\""), int(K::String));

    line = QStringLiteral("    V = wait after(\"key ${TAG}\", 1, 4) exists timeout 1000ms");
    QCOMPARE(kindAt(line, "\"key"), int(K::String));
    QCOMPARE(kindAt(line, "${TAG}"), int(K::Variable));  // 文本里的变量单独上色
    QCOMPARE(kindAt(line, "1,"), int(K::Number));
    QCOMPARE(kindAt(line, "1000ms"), int(K::Number));
    QCOMPARE(kindAt(line, "timeout"), int(K::Keyword));

    line = QStringLiteral("    while expr(RETRY < 3 && line.includes(\")\")) max 10 {");
    QCOMPARE(kindAt(line, "RETRY"), int(K::Expression));
    QCOMPARE(kindAt(line, "line.includes"), int(K::Expression));
    QCOMPARE(kindAt(line, "max"), int(K::Keyword));   // 表达式在配对的右括号结束，引号里的括号不算
    QCOMPARE(kindAt(line, "10"), int(K::Number));

    line = QStringLiteral("    @\"等 CRC\" log \"a // b\" // 注释");
    QCOMPARE(kindAt(line, "@"), int(K::Label));
    QCOMPARE(kindAt(line, "\"a"), int(K::String));    // 文本里的 // 不是注释
    QCOMPARE(kindAt(line, "// 注释"), int(K::Comment));
    QCOMPARE(FlowCodeHighlighter::colorKey(K::Variable), QStringLiteral("codeVariable"));

    // var 判断目标、双赋值左边两个变量、字符串内未闭合 ${ 不越过右引号、多行 script """...""" 块
    line = QStringLiteral("    if var FLASH_CRC != \"${a\" { log \"ok\" }");
    QCOMPARE(kindAt(line, "var"), int(K::Keyword));
    QCOMPARE(kindAt(line, "FLASH_CRC"), int(K::Variable));
    QCOMPARE(kindAt(line, "\"${a\""), int(K::String));
    QCOMPARE(kindAt(line, "log"), int(K::Keyword));

    line = QStringLiteral("    OUT, CODE = run \"python3\"");
    QCOMPARE(kindAt(line, "OUT"), int(K::Variable));
    QCOMPARE(kindAt(line, "CODE"), int(K::Variable));
    QCOMPARE(kindAt(line, "run"), int(K::Keyword));

    bool inTriple = false;
    const auto openSpans = FlowCodeHighlighter::classify(QStringLiteral("    S = script \"\"\""), false, &inTriple);
    QVERIFY(inTriple);
    QVERIFY(!openSpans.isEmpty());
    const auto midSpans = FlowCodeHighlighter::classify(QStringLiteral("    if (vars.X) return 1;"), inTriple, &inTriple);
    QVERIFY(inTriple);
    QCOMPARE(midSpans.size(), 1);
    QCOMPARE(midSpans.first().kind, K::Expression);
    const auto closeSpans = FlowCodeHighlighter::classify(QStringLiteral("    \"\"\""), inTriple, &inTriple);
    QVERIFY(!inTriple);
    QVERIFY(!closeSpans.isEmpty());
}

// 计算校验：换输入来源只显示对应的项；算法、期望值、存变量拼成配置
void TestAutomationUi::checksumStepForm()
{
    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("固件");
    entry.tags = {QStringLiteral("0x1234")};
    entry.path = QStringLiteral("/tmp/firmware.bin");
    files.add(entry);

    Step step;
    step.type = Step::Type::Checksum;
    step.checksumSource = Step::ChecksumSource::Hex;
    StepDialog dialog(step, {}, {}, nullptr, &files, {{QStringLiteral("CMD"), QStringLiteral("01")}});
    auto *source = dialog.findChild<QComboBox *>(QStringLiteral("checksumSource"));
    auto *data = dialog.findChild<QLineEdit *>(QStringLiteral("checksumData"));
    auto *path = dialog.findChild<QLineEdit *>(QStringLiteral("checksumPath"));
    auto *file = dialog.findChild<QComboBox *>(QStringLiteral("transferFile"));
    auto *model = dialog.findChild<QComboBox *>(QStringLiteral("checksumModel"));
    auto *expect = dialog.findChild<QLineEdit *>(QStringLiteral("checksumExpect"));
    auto *saveAs = dialog.findChild<QLineEdit *>(QStringLiteral("checksumSaveAs"));
    auto *sizeAs = dialog.findChild<QLineEdit *>(QStringLiteral("checksumSizeAs"));
    QVERIFY(source && data && path && file && model && expect && saveAs && sizeAs);
    dialog.show();
    QVERIFY(data->isVisible() && !path->isVisible() && !file->isVisible());
    QVERIFY(!okButton(&dialog)->isEnabled());  // 数据还空着

    data->setText(QStringLiteral("AA 55 ${CMD}"));
    model->setCurrentText(QStringLiteral("CRC-16/MODBUS"));
    expect->setText(QStringLiteral("${EXPECT}"));
    saveAs->setText(QStringLiteral("CRC"));
    QVERIFY(okButton(&dialog)->isEnabled());
    Step result = dialog.step();
    QCOMPARE(result.checksumSource, Step::ChecksumSource::Hex);
    QCOMPARE(result.checksumInput, QStringLiteral("AA 55 ${CMD}"));
    QCOMPARE(result.checksum.preset, QStringLiteral("CRC-16/MODBUS"));
    QCOMPARE(result.expect, QStringLiteral("${EXPECT}"));
    QCOMPARE(result.saveAs, QStringLiteral("CRC"));

    // 电脑上的文件：路径空着不能确定
    source->setCurrentIndex(1);
    QVERIFY(path->isVisible() && !data->isVisible());
    QVERIFY(!okButton(&dialog)->isEnabled());
    path->setText(QStringLiteral("${BUILD_DIR}/app.bin"));
    sizeAs->setText(QStringLiteral("FW_SIZE"));
    QVERIFY(okButton(&dialog)->isEnabled());
    result = dialog.step();
    QCOMPARE(result.checksumSource, Step::ChecksumSource::Path);
    QCOMPARE(result.checksumInput, QStringLiteral("${BUILD_DIR}/app.bin"));
    QCOMPARE(result.sizeAs, QStringLiteral("FW_SIZE"));

    // 文件区：按标签
    source->setCurrentIndex(0);
    QVERIFY(file->isVisible() && !path->isVisible());
    selectData(dialog.findChild<QComboBox *>(QStringLiteral("transferFileBy")), int(FileStore::Match::Tag));
    selectData(file, QStringLiteral("0x1234"));
    result = dialog.step();
    QCOMPARE(result.checksumSource, Step::ChecksumSource::File);
    QCOMPARE(result.file, QStringLiteral("0x1234"));
    QCOMPARE(result.fileBy, FileStore::Match::Tag);
    const QString text = describeStep(result, nullptr);
    QVERIFY2(text == QStringLiteral("CRC, FW_SIZE = CRC-16/MODBUS(标签「0x1234」) · 期望 ${EXPECT}"), qPrintable(text));

    // 模型选变量：参数不可编辑，存成 ${CMD}
    model->setCurrentText(QStringLiteral("${CMD}"));
    QCOMPARE(model->currentText(), QStringLiteral("${CMD}"));
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().checksum.preset, QStringLiteral("${CMD}"));
    // 重新打开：还是选着这个变量
    StepDialog reopened(dialog.step(), {}, {}, nullptr, &files, {{QStringLiteral("CMD"), QStringLiteral("01")}});
    QCOMPARE(reopened.findChild<QComboBox *>(QStringLiteral("checksumModel"))->currentText(), QStringLiteral("${CMD}"));
}

// 遍历文件夹(循环第 4 种方式)和文件标签步骤的表单(#13)
// 查找范围(#13)：限定文件夹 + 通配符 + 取最新；遍历的排序、刷新
void TestAutomationUi::fileScopeForm()
{
    FileStore files;
    const QString online = files.addFolder(QStringLiteral("NAS"));
    files.setFolderRemote(online, QStringLiteral("c1:/fw"));
    FileEntry entry;
    entry.name = QStringLiteral("a.bin");
    entry.folder = QStringLiteral("固件");
    entry.path = QStringLiteral("/tmp/a.bin");
    files.add(entry);

    Step transfer;
    transfer.type = Step::Type::Transfer;
    transfer.file = QStringLiteral("a.bin");
    StepDialog dialog(transfer, {}, {}, nullptr, &files, {});
    dialog.show();
    auto *file = dialog.findChild<QComboBox *>(QStringLiteral("transferFile"));
    auto *scoped = dialog.findChild<QCheckBox *>(QStringLiteral("fileScoped"));
    auto *folder = dialog.findChild<QComboBox *>(QStringLiteral("fileFolder"));
    auto *newest = dialog.findChild<QCheckBox *>(QStringLiteral("fileNewest"));
    auto *refresh = dialog.findChild<QCheckBox *>(QStringLiteral("fileRefresh"));
    QVERIFY(file && scoped && folder && newest && refresh);
    QVERIFY(!folder->isEnabled());
    QVERIFY(folder->findText(QStringLiteral("NAS")) >= 0);
    QCOMPARE(folder->itemData(folder->findText(QStringLiteral("NAS")), Qt::ToolTipRole).toString(),
             QStringLiteral("在线文件夹"));  // 在线文件夹带图标和提示
    scoped->setChecked(true);
    QVERIFY(folder->isEnabled());
    folder->setCurrentText(QStringLiteral("NAS/"));
    file->setCurrentText(QStringLiteral("*.bin"));
    newest->setChecked(true);
    refresh->setChecked(true);
    QVERIFY(okButton(&dialog)->isEnabled());
    Step result = dialog.step();
    QVERIFY(result.fileScoped && result.fileNewest && result.fileRefresh && result.fileDownload);
    QCOMPARE(result.fileFolder, QStringLiteral("NAS"));
    QCOMPARE(result.file, QStringLiteral("*.bin"));

    // 再打开：回填
    StepDialog again(result, {}, {}, nullptr, &files, {});
    QVERIFY(again.findChild<QCheckBox *>(QStringLiteral("fileScoped"))->isChecked());
    QCOMPARE(again.step().toJson(), result.toJson());

    Step repeat;
    repeat.type = Step::Type::Repeat;
    repeat.forEach = true;
    repeat.forEachFolder = QStringLiteral("NAS");
    repeat.forEachSort = QStringLiteral("newest");
    repeat.fileRefresh = true;
    StepDialog each(repeat, {}, {}, nullptr, &files, {});
    auto *sort = each.findChild<QComboBox *>(QStringLiteral("eachSort"));
    QVERIFY(sort && each.findChild<QCheckBox *>(QStringLiteral("eachRefresh"))->isChecked());
    QCOMPARE(sort->currentData().toString(), QStringLiteral("newest"));
    sort->setCurrentIndex(2);
    result = each.step();
    QCOMPARE(result.forEachSort, QStringLiteral("oldest"));
    QVERIFY(result.fileRefresh);
}

void TestAutomationUi::forEachAndFileTagForm()
{
    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("a.bin");
    entry.folder = QStringLiteral("固件/主控");
    entry.path = QStringLiteral("/tmp/a.bin");
    files.add(entry);

    Step repeat;
    repeat.type = Step::Type::Repeat;
    repeat.times = 3;
    StepDialog dialog(repeat, {}, {}, nullptr, &files, {});
    auto *mode = dialog.findChild<QComboBox *>(QStringLiteral("repeatMode"));
    auto *source = dialog.findChild<QComboBox *>(QStringLiteral("eachSource"));
    auto *folder = dialog.findChild<QComboBox *>(QStringLiteral("eachFolder"));
    auto *dir = dialog.findChild<QLineEdit *>(QStringLiteral("eachDir"));
    auto *filter = dialog.findChild<QLineEdit *>(QStringLiteral("eachFilter"));
    QVERIFY(mode && source && folder && dir && filter);
    dialog.show();
    QVERIFY(!folder->isVisible());
    mode->setCurrentIndex(3);
    QVERIFY(folder->isVisible() && !dir->isVisible());
    QVERIFY(folder->findText(QStringLiteral("固件/主控")) >= 0);
    folder->setCurrentText(QStringLiteral("固件/主控"));
    filter->setText(QStringLiteral("*.bin"));
    QVERIFY(okButton(&dialog)->isEnabled());
    Step result = dialog.step();
    QVERIFY(result.forEach && !result.forEachDisk);
    QCOMPARE(result.forEachFolder, QStringLiteral("固件/主控"));
    QCOMPARE(result.forEachFilter, QStringLiteral("*.bin"));
    QCOMPARE(result.forEachAs, QStringLiteral("F"));
    // 电脑上的文件夹：路径空着不能确定
    source->setCurrentIndex(1);
    QVERIFY(dir->isVisible() && !folder->isVisible());
    QVERIFY(!okButton(&dialog)->isEnabled());
    dir->setText(QStringLiteral("${FW_DIR}"));
    QVERIFY(okButton(&dialog)->isEnabled());
    result = dialog.step();
    QVERIFY(result.forEachDisk);
    QCOMPARE(result.forEachFolder, QStringLiteral("${FW_DIR}"));

    Step tag;
    tag.type = Step::Type::File;
    StepDialog tagDialog(tag, {}, {}, nullptr, &files, {{QStringLiteral("F"), QString()}});
    auto *target = tagDialog.findChild<QComboBox *>(QStringLiteral("fileTarget"));
    auto *add = tagDialog.findChild<QLineEdit *>(QStringLiteral("tagsAdd"));
    auto *remove = tagDialog.findChild<QLineEdit *>(QStringLiteral("tagsRemove"));
    auto *prefix = tagDialog.findChild<QLineEdit *>(QStringLiteral("tagPrefix"));
    auto *conflict = tagDialog.findChild<QComboBox *>(QStringLiteral("tagConflict"));
    QVERIFY(target && add && remove && prefix && conflict);
    tagDialog.show();
    QVERIFY(!okButton(&tagDialog)->isEnabled());  // 文件、标签都空着
    target->setCurrentText(QStringLiteral("${F}"));
    QVERIFY(!okButton(&tagDialog)->isEnabled());
    add->setText(QStringLiteral("CRC:${CRC}，已校验"));
    prefix->setText(QStringLiteral("CRC:"));
    conflict->setCurrentIndex(2);
    QVERIFY(okButton(&tagDialog)->isEnabled());
    result = tagDialog.step();
    QCOMPARE(result.file, QStringLiteral("${F}"));
    QCOMPARE(result.tagsAdd, (QStringList{QStringLiteral("CRC:${CRC}"), QStringLiteral("已校验")}));
    QCOMPARE(result.tagRemovePrefix, QStringLiteral("CRC:"));
    QVERIFY(result.tagConflict == Step::TagConflict::Move);
    const QString text = describeStep(result, nullptr);
    QVERIFY2(text.contains(QStringLiteral("CRC:${CRC}")) && text.contains(QStringLiteral("转移")), qPrintable(text));
}

QTEST_MAIN(TestAutomationUi)
#include "tst_automationui.moc"

// 扩展步骤(扩展系统已移除)：老流程里的配置能打开、能改参数，确定后原样保留，描述里标出已不再支持
void TestAutomationUi::extensionStepForm()
{
    Step step;
    step.type = Step::Type::Extension;
    step.extensionStep = QStringLiteral("acme.readReg");
    step.extensionArgs = {{QStringLiteral("mode"), QStringLiteral("ASCII")}, {QStringLiteral("legacy"), QStringLiteral("x")}};
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {});
    auto *modeEdit = dialog.findChild<QLineEdit *>(QStringLiteral("extensionArg_mode"));
    auto *legacyEdit = dialog.findChild<QLineEdit *>(QStringLiteral("extensionArg_legacy"));
    auto *saveAs = dialog.findChild<QLineEdit *>(QStringLiteral("extensionSaveAs"));
    QVERIFY(modeEdit && legacyEdit && saveAs);
    QCOMPARE(modeEdit->text(), QStringLiteral("ASCII"));
    modeEdit->setText(QStringLiteral("RTU"));
    saveAs->setText(QStringLiteral("REG"));
    QVERIFY(okButton(&dialog)->isEnabled());
    const Step result = dialog.step();
    QCOMPARE(result.extensionStep, QStringLiteral("acme.readReg"));
    QCOMPARE(result.saveAs, QStringLiteral("REG"));
    QCOMPARE(result.extensionArgs.size(), 2);
    QVERIFY(result.extensionArgs.contains(qMakePair(QStringLiteral("mode"), QStringLiteral("RTU"))));
    QVERIFY(result.extensionArgs.contains(qMakePair(QStringLiteral("legacy"), QStringLiteral("x"))));
    const QString text = describeStep(result, nullptr);
    QVERIFY2(text.startsWith(QStringLiteral("REG = acme.readReg：")) && text.contains(QStringLiteral("mode = RTU"))
                 && text.endsWith(QStringLiteral("(已不再支持)")),
             qPrintable(text));
}

// 条件判断与关键字提取的「忽略大小写」在界面上可见、可切，且打开再确定不会抹掉 nocase
void TestAutomationUi::matchEditorKeepsIgnoreCase()
{
    Step step;
    step.type = Step::Type::If;
    step.variable = QStringLiteral("FLASH_CRC");
    step.extract.mode = Extract::Mode::AfterKeyword;
    step.extract.keyword = QStringLiteral("INV Flash CRC");
    step.extract.caseSensitive = false;
    step.condition.op = Condition::Op::NotEqual;
    step.condition.expected = QStringLiteral("${FLASH_TARGET}");
    step.condition.caseSensitive = false;

    StepDialog dialog(step, {}, {}, nullptr, nullptr, {{QStringLiteral("FLASH_TARGET"), QStringLiteral("C1B8")}});
    auto *condIgnore = dialog.findChild<QCheckBox *>(QStringLiteral("matchIgnoreCase"));
    auto *extIgnore = dialog.findChild<QCheckBox *>(QStringLiteral("extractIgnoreCase"));
    QVERIFY(condIgnore && extIgnore);
    QVERIFY(condIgnore->isChecked());
    QVERIFY(extIgnore->isChecked());

    // 直接保存：两处 caseSensitive = false 必须原样保留
    const Step kept = dialog.step();
    QVERIFY(!kept.condition.caseSensitive);
    QVERIFY(!kept.extract.caseSensitive);

    // 取消勾选后再保存：恢复区分大小写
    condIgnore->setChecked(false);
    extIgnore->setChecked(false);
    const Step sensitive = dialog.step();
    QVERIFY(sensitive.condition.caseSensitive);
    QVERIFY(sensitive.extract.caseSensitive);
}

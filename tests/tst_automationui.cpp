// 自动化相关对话框的界面测试：按 objectName 找到控件，像用户一样改，再看对话框交出来的配置对不对。
// 引擎的检查在 tst_automation 里测；这里只测界面有没有把填的内容正确地拼成配置
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTest>
#include <QTimer>

#include "automation/automationstore.h"
#include "comm/filetransfer.h"
#include "data/filestore.h"
#include "ui/ruledialog.h"
#include "ui/stepdialog.h"
#include "ui/variableprompt.h"

using namespace Automation;

class TestAutomationUi : public QObject
{
    Q_OBJECT
private slots:
    void transferByTagVariable();
    void transferLegacyOptions();
    void waitForBytes();
    void recordColumns();
    void ruleTimerAndBytes();
    void variablePromptFillsValues();
    void variablePromptRejectsInvalid();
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
    StepDialog dialog(step, {}, {}, nullptr, &files, variables, {});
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
    StepDialog dialog(step, {}, {}, nullptr, &files, variables, {});
    QVERIFY(okButton(&dialog)->isEnabled());
    QCOMPARE(dialog.step().fileBy, FileStore::Match::Tag);
    QCOMPARE(dialog.step().file, QStringLiteral("${FLASH_TARGET}"));
    QVERIFY(dialog.step().ownTransferOptions);
    QCOMPARE(dialog.step().transferOptions.protocol, TransferOptions::Protocol::Xmodem1K);
}

// 等待：改成按字节等，填了字节才能确定
void TestAutomationUi::waitForBytes()
{
    Step step;
    step.type = Step::Type::Wait;
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {}, {});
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

// 记录到表格：每行一列「列名 = 值」
void TestAutomationUi::recordColumns()
{
    Step step;
    step.type = Step::Type::Record;
    StepDialog dialog(step, {}, {}, nullptr, nullptr, {}, {});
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

QTEST_MAIN(TestAutomationUi)
#include "tst_automationui.moc"

#include <QCheckBox>
#include <QTest>
#include <QToolButton>
#include <QComboBox>
#include <QSignalSpy>
#include <QTableView>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QTimer>
#include <QDialog>
#include <QPlainTextEdit>
#include "ui/channelpanel.h"

#include "data/channelstore.h"
#include "data/virtualchannelmanager.h"
#include "data/functionmanager.h"
#include "ui/virtualchannelgrapheditor.h"
#include "ui/channellistmodel.h"

class TestVirtualGraphEditor : public QObject
{
    Q_OBJECT

private slots:
    void codeRoundTrip();
    void missingInputIsPreserved();
    void channelRowsFollowStableSlots();
    void scriptErrorIsVisible();
    void channelSearchAndBatchBinding();
    void clickingErrorOpensEditor();
    void functionErrorIsVisible();
};

void TestVirtualGraphEditor::functionErrorIsVisible()
{
    ChannelStore store;
    FunctionManager functions(&store);
    FunctionDefinition def;
    def.id = "broken-function";
    def.name = "broken";
    def.code = "function tick(ctx) { throw new Error('function failed'); }";
    def.outputs = {{"value", "output", "V", Qt::red}};
    QVERIFY(functions.addFunction(def));
    store.appendFrames({{1}});
    functions.processFramesAt({{1}}, 1.0);
    ChannelListModel model(&store);
    model.setFunctions(&functions);
    for (int row = 0; row < model.rowCount(); ++row) {
        if (model.channelIndexAt(row) != 0) continue;
        const auto value = model.index(row, ChannelListModel::ValueColumn);
        QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QStringLiteral("脚本出错"));
        QVERIFY(model.data(value, Qt::ToolTipRole).toString().contains("function failed"));
        return;
    }
    QFAIL("function output missing");
}

void TestVirtualGraphEditor::channelSearchAndBatchBinding()
{
    ChannelStore store;
    VirtualChannelManager manager(&store);
    QVERIFY(manager.addVirtualChannel("virtual", "V", Qt::red, "function tick(ctx) { return 1; }"));
    store.applyMeta({{"current", "A"}, {"speed", "rpm"}});
    ChannelPanel panel(&store, &manager, nullptr);
    auto *table = panel.findChild<QTableView *>("channelTable");
    auto *search = panel.findChild<QLineEdit *>("channelSearch");
    auto *bind = panel.findChild<QPushButton *>("bindSelectedChannels");
    QVERIFY(table && search && bind);
    QSignalSpy selected(&panel, &ChannelPanel::channelsRequested);
    auto *selection = table->selectionModel();
    selection->select(table->model()->index(0, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection->select(table->model()->index(3, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    bind->click();
    QCOMPARE(selected.size(), 1);
    const auto channels = qvariant_cast<QList<int>>(selected.first().first());
    QVERIFY(channels.contains(0)); // 虚拟通道实际存储槽是 0，不是表格的第 3 行
    QVERIFY(channels.contains(1));
    search->setText("RPM");
    QVERIFY(table->isRowHidden(0));
    QVERIFY(!table->isRowHidden(1));
    QVERIFY(table->isRowHidden(3));
    QVERIFY(selection->selectedRows().isEmpty()); // 隐藏的通道不能被意外批量加入
    search->clear();
    panel.findChild<QToolButton *>("virtualChannels")->click();
    QVERIFY(table->isRowHidden(3));
    QVERIFY(!table->isRowHidden(0));
}

void TestVirtualGraphEditor::clickingErrorOpensEditor()
{
    ChannelStore store;
    VirtualChannelManager manager(&store);
    QVERIFY(manager.addVirtualChannel("broken", "", Qt::red, "function tick(ctx) {\n throw new Error('failed');\n}"));
    manager.advanceIdleTo(0.1);
    ChannelPanel panel(&store, &manager, nullptr);
    panel.resize(420, 450);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *table = panel.findChild<QTableView *>("channelTable");
    bool opened = false;
    QTimer::singleShot(50, &panel, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *code = dialog->findChild<QPlainTextEdit *>();
        opened = code && code->textCursor().blockNumber() == 1;
        dialog->reject();
    });
    const auto index = table->model()->index(0, ChannelListModel::ValueColumn);
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, table->visualRect(index).center());
    QVERIFY(opened);
}

void TestVirtualGraphEditor::scriptErrorIsVisible()
{
    ChannelStore store;
    VirtualChannelManager manager(&store);
    ChannelListModel model(&store);
    model.setVirtualChannels(&manager);
    QVERIFY(manager.addVirtualChannel("bad", "", Qt::red,
        "function tick(ctx) { throw new Error('broken'); }"));
    manager.advanceIdleTo(0.1);
    const auto value = model.index(0, ChannelListModel::ValueColumn);
    QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QStringLiteral("脚本出错"));
    QVERIFY(model.data(value, Qt::ToolTipRole).toString().contains("broken"));
    QVERIFY(manager.updateVirtualChannel(0, "fixed", "", Qt::red,
        "function tick(ctx) { return 7; }"));
    manager.advanceIdleTo(0.2);
    QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QString("7"));
}

void TestVirtualGraphEditor::codeRoundTrip()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("A相"), QStringLiteral("V")}});

    VirtualChannelGraphEditor editor(&store);
    editor.resetToDefault();
    const QString code = editor.code();
    QVERIFY(code.contains(QStringLiteral("velix-graph:")));

    VirtualChannelGraphEditor other(&store);
    QVERIFY(other.applyCode(code));
    QCOMPARE(other.code(), code);

    // 手动改代码后哈希对不上，不能再反解析成图形
    QVERIFY(!other.applyCode(code + QStringLiteral("// manual change\n")));

    // 加条件分支也能往返
    auto *enabled = editor.findChild<QCheckBox *>();
    QVERIFY(enabled);
    enabled->setChecked(true);
    const QString conditional = editor.code();
    QVERIFY(conditional.contains(QStringLiteral("if (value")));
    VirtualChannelGraphEditor third(&store);
    QVERIFY(third.applyCode(conditional));
    QCOMPARE(third.code(), conditional);

    // 步骤卡片也能往返
    for (QToolButton *button : editor.findChildren<QToolButton *>()) {
        if (button->text().contains(QStringLiteral("添加处理步骤"))) {
            button->click();
            break;
        }
    }
    const QString withStep = editor.code();
    QVERIFY(withStep.contains(QStringLiteral("value = value +")));
    VirtualChannelGraphEditor fourth(&store);
    QVERIFY(fourth.applyCode(withStep));
    QCOMPARE(fourth.code(), withStep);
}

void TestVirtualGraphEditor::missingInputIsPreserved()
{
    ChannelStore store;
    store.applyMeta({{"A相", "V"}});
    VirtualChannelGraphEditor editor(&store);
    const QString code = editor.code(); // 默认实际通道 A相
    ChannelStore empty;
    VirtualChannelGraphEditor restored(&empty);
    QVERIFY(restored.applyCode(code));
    QCOMPARE(restored.code(), code);
    QSignalSpy changed(&restored, &VirtualChannelGraphEditor::graphChanged);
    empty.applyMeta({{"B相", "V"}});
    QCOMPARE(restored.code(), code);
    QCOMPARE(changed.count(), 0); // 数据源刷新不能悄悄覆盖用户的代码
    auto *input = restored.findChild<QComboBox *>("virtualInputChannel");
    QVERIFY(input->findText("A相") >= 0);
    QVERIFY(input->findText("B相") >= 0);
}

void TestVirtualGraphEditor::channelRowsFollowStableSlots()
{
    ChannelStore store;
    ChannelListModel model(&store);
    store.addVirtualChannel("V", "", Qt::red);
    store.applyMeta({{"A", "A"}, {"B", "V"}});
    QCOMPARE(model.rowCount(), 4);
    QCOMPARE(model.separatorRow(), 2);
    QCOMPARE(model.channelIndexAt(0), 1);
    QCOMPARE(model.channelIndexAt(1), 2);
    QCOMPARE(model.channelIndexAt(2), -1);
    QCOMPARE(model.channelIndexAt(3), 0);
    QVERIFY(model.setData(model.index(3, ChannelListModel::NameColumn), "renamed V", Qt::EditRole));
    QCOMPARE(store.channel(0).name, QString("renamed V"));
    QCOMPARE(store.channel(1).name, QString("A"));
}

QTEST_MAIN(TestVirtualGraphEditor)
#include "tst_virtualgrapheditor.moc"

#include <QCheckBox>
#include <QTest>
#include <QToolButton>
#include <QComboBox>
#include <QSignalSpy>

#include "data/channelstore.h"
#include "data/virtualchannelmanager.h"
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
};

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

#include <QAction>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QTest>
#include <QImage>
#include <QWheelEvent>
#include <QJsonObject>
#include <QJsonArray>
#include <QSettings>
#include <QKeySequenceEdit>
#include <QTableWidget>
#include <QListWidget>
#include "data/channelprofiles.h"
#include "ui/channelprofilesdialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/smoothing.h"
#include <QDialogButtonBox>
#include <QSpinBox>
#include <QToolButton>
#include <QComboBox>
#include <QSignalSpy>
#include <QTableView>
#include <QHeaderView>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QTimer>
#include <QMenu>
#include <QInputDialog>
#include <QJsonDocument>
#include <QDialog>
#include <QJSEngine>
#include <QPlainTextEdit>
#include "scripttimeout.h"
#include "ui/channelpanel.h"

#include "data/channelstore.h"
#include "testfunctions.h"
#include "data/functionmanager.h"
#include "ui/virtualchannelgrapheditor.h"
#include "ui/channellistmodel.h"
#include "ui/functiondialog.h"
#include "data/functiongraph.h"
#include "data/functionscript.h"
#include <QLabel>
#include <QGroupBox>
#include <QScrollArea>
#include "ui/shortcutdialog.h"
#include "ui/shortcuts.h"
#include "ui/standardbuttontext.h"
#include "ui/glowfader.h"
#include "ui/tile.h"
#include "ui/waveformview.h"
#include "data/timewindow.h"

class TestVirtualGraphEditor : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        relaxScriptTimeout();
        // 没有组织名时 Windows 上的 QSettings(注册表)什么都存不进去：列宽保存的测试在 Windows 上等于没测
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_virtualgrapheditor"));
    }
    void codeRoundTrip();
    void channelProfilesDialog();
    void channelTemplates();
    void newChannelTemplateOffline();
    void independentTemplateFields();
    void manualTemplateHidesDeviceNames();
    void legacyChannelTemplate();
    void templateChannelCounts();
    void customProtocolStaticFrames();
    void waveformFrameDivisor();
    void addressColumnSeparateFromName();
    void functionReadsByAddress();
    void commonFilters();
    void missingInputIsPreserved();
    void channelRowsFollowStableSlots();
    void scriptErrorIsVisible();
    void channelSearchAndBatchBinding();
    void changingUnitPreservesNameWidth();
    void unitColumnFillsTheRest();
    void clickingErrorOpensEditor();
    void functionErrorIsVisible();
    void bindingsFollowRemovedChannels();
    void runModeFollowsGraphSource();
    void paceSavedFromDialog();
    void examplesCompileAndTry();
    void syntaxErrorMarkedWhileTyping();
    void shortcutsSaveAndConflict();
    void zoomAroundMouseWhenPaused();
    void pointsOnlyDraws();
    void decimatedScrollDoesNotShimmer();
    void yWheelZoomIsSmooth();
    void standardButtonsInChinese();
    void glowFadesSlowly();
};

void TestVirtualGraphEditor::commonFilters()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("A"), QString()}});
    VirtualChannelGraphEditor editor(&store);
    editor.findChild<QComboBox *>("virtualSource")->setCurrentIndex(
        editor.findChild<QComboBox *>("virtualSource")->findData(QStringLiteral("channel")));
    editor.findChild<QComboBox *>("virtualInputChannel")->setCurrentText(QStringLiteral("A"));
    auto *add = [&editor] {
        for (auto *button : editor.findChildren<QToolButton *>())
            if (button->text().contains(QStringLiteral("添加处理步骤"))) return button;
        return static_cast<QToolButton *>(nullptr);
    }();
    QVERIFY(add);
    add->click();
    for (const QString &op : {QStringLiteral("movingAverage"), QStringLiteral("lowPass"),
                              QStringLiteral("highPass"), QStringLiteral("kalman")}) {
        auto *choice = [&editor, &op] {
            for (auto *box : editor.findChildren<QComboBox *>())
                if (box->findData(op) >= 0) return box;
            return static_cast<QComboBox *>(nullptr);
        }();
        QVERIFY(choice);
        choice->setCurrentIndex(choice->findData(op));  // 换了运算填上默认值
        const QJsonObject graph = editor.graph();
        VirtualChannelGraphEditor restored(&store);
        restored.setGraph(graph);
        QCOMPARE(restored.graph(), graph);

        FunctionDefinition def = singleFunction(QStringLiteral("f"), {}, Qt::red, graph);
        FunctionScript script;
        QString error;
        QVERIFY2(script.compile(def, &error), qPrintable(error));
        int runs = 0;
        auto run = [&script, &runs](int sample) {
            QList<double> out;
            script.tryOnce(runs++, {{QStringLiteral("A"), double(sample)}}, &out);
            return out.value(0);
        };
        if (op == QLatin1String("movingAverage")) {
            QCOMPARE(run(10), 10.0);
            QCOMPARE(run(20), 15.0);
            QCOMPARE(run(30), 20.0);
        } else if (op == QLatin1String("lowPass")) {
            QCOMPARE(run(10), 10.0);
            QCOMPARE(run(20), 12.0);
        } else if (op == QLatin1String("highPass")) {
            QCOMPARE(run(10), 0.0);
            QCOMPARE(run(20), 2.0);
        } else {
            QCOMPARE(run(10), 10.0);  // 卡尔曼：第一个点原样
            QVERIFY(run(20) > 10.0);
        }
    }
}

// 通道列表：名字是名字、地址是地址，分两列；改名不影响地址；reset(换数据源)清掉地址
void TestVirtualGraphEditor::addressColumnSeparateFromName()
{
    ChannelStore store;
    store.setAddresses({QStringLiteral("45404"), QStringLiteral("45405")});
    store.applyMeta({{QStringLiteral("45404"), QString()}, {QStringLiteral("45405"), QString()}});
    store.setAlias(0, QStringLiteral("A相"));
    ChannelListModel model(&store);
    QCOMPARE(model.data(model.index(0, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("A相"));
    QCOMPARE(model.data(model.index(0, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(),
             QStringLiteral("45404"));
    QCOMPARE(model.data(model.index(1, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(),
             QStringLiteral("45405"));
    QCOMPARE(model.headerData(ChannelListModel::AddressColumn, Qt::Horizontal, Qt::DisplayRole).toString(),
             QStringLiteral("通道"));
    QCOMPARE(model.headerData(ChannelListModel::NameColumn, Qt::Horizontal, Qt::DisplayRole).toString(),
             QStringLiteral("名称"));
    // 没起名的(名字就是地址)：名字那一格写「未命名」，编辑框里先空着
    const auto unnamed = model.index(1, ChannelListModel::NameColumn);
    QCOMPARE(model.data(unnamed, Qt::DisplayRole).toString(), QStringLiteral("未命名"));
    QCOMPARE(model.data(unnamed, Qt::EditRole).toString(), QString());
    QVERIFY(store.hasAddresses());
    store.reset();
    QVERIFY(!store.hasAddresses());
    // 不是 Modbus(没给地址)：地址是第几路，设备没起名的显示「未命名」，用 #CH 起了名的显示名字
    store.setAlias(0, QString());  // 起的名按编号记，换数据源也留着：先清掉
    store.applyMeta({{QString(), QString()}, {QStringLiteral("电流"), QString()}});
    QCOMPARE(model.data(model.index(0, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(), QStringLiteral("CH0"));
    QCOMPARE(model.data(model.index(0, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("未命名"));
    QCOMPARE(model.data(model.index(1, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(), QStringLiteral("CH1"));
    QCOMPARE(model.data(model.index(1, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("电流"));
}

// function 的公式里按地址(Modbus 40001)也能取通道，侧边栏改了名照样能用
void TestVirtualGraphEditor::functionReadsByAddress()
{
    ChannelStore store;
    FunctionManager functions(&store);
    store.setAddresses({QStringLiteral("40001")});
    store.applyMeta({{QStringLiteral("40001"), QString()}});
    store.setAlias(0, QStringLiteral("A相"));
    QVERIFY(addSingle(functions, "byAddress", "", Qt::red,
                      channelGraph("40001", {graphStep("*", "2"), graphStep("+", "A相")})));
    store.appendFrames({{5.0f}});
    functions.processFramesAt({{5.0f}}, 1.0);
    const int output = store.findChannel(QStringLiteral("byAddress"));
    QVERIFY(output >= 0);
    QCOMPARE(store.valueAt(output, 0), 15.0f);
}

void TestVirtualGraphEditor::functionErrorIsVisible()
{
    ChannelStore store;
    FunctionManager functions(&store);
    FunctionDefinition def = singleFunction("broken", "V", Qt::red, constantGraph(1, {graphStep("nofunc")}));
    def.id = "broken-function";
    def.outputs = {{"value", "output", "V", Qt::red}};
    QVERIFY(!functions.addFunction(def));          // 编译不过：不新建
    functions.setDefinitions({def.toJson()});       // 读布局时编译不过的照样留着，显示出错
    store.appendFrames({{1}});
    functions.processFramesAt({{1}}, 1.0);
    ChannelListModel model(&store);
    model.setFunctions(&functions);
    for (int row = 0; row < model.rowCount(); ++row) {
        const int channel = model.channelIndexAt(row);
        if (channel < 0 || channel >= store.count() || store.channel(channel).name != QStringLiteral("output")) continue;
        const auto value = model.index(row, ChannelListModel::ValueColumn);
        QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QStringLiteral("配置有误"));
        QVERIFY(model.data(value, Qt::ToolTipRole).toString().contains("nofunc"));
        return;
    }
    QFAIL("function output missing");
}

void TestVirtualGraphEditor::channelSearchAndBatchBinding()
{
    ChannelStore store;
    FunctionManager manager(&store);
    QVERIFY(addSingle(manager, "virtual", "V", Qt::red, constantGraph(1)));
    store.applyMeta({{"current", "A"}, {"speed", "rpm"}});
    ChannelPanel panel(&store, &manager);
    auto *table = panel.findChild<QTableView *>("channelTable");
    auto *search = panel.findChild<QLineEdit *>("channelSearch");
    QVERIFY(table && search);
    auto *selection = table->selectionModel();
    selection->select(table->model()->index(0, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection->select(table->model()->index(3, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    const QList<int> channels = panel.selectedChannels();
    QCOMPARE(channels.size(), 2);
    QVERIFY(channels.contains(0)); // 虚拟通道实际存储槽是 0，不是表格的第 3 行
    QVERIFY(channels.contains(1));
    search->setText("RPM");
    QVERIFY(table->isRowHidden(0));
    QVERIFY(!table->isRowHidden(1));
    QVERIFY(table->isRowHidden(3));
    QVERIFY(selection->selectedRows().isEmpty()); // 隐藏的通道不能被意外批量加入
    search->clear();
    QVERIFY(!table->isRowHidden(0));
    QVERIFY(!table->isRowHidden(2)); // 实际和虚拟之间的分隔行
}

void TestVirtualGraphEditor::changingUnitPreservesNameWidth()
{
    QSettings settings;
    const auto oldWidths = settings.value("channelList/columnWidths");
    settings.setValue("channelList/columnWidths", QVariantList{60, 56, 800, 300});
    settings.sync();  // Windows 上设置在注册表里，sync 了面板读的时候才看得到
    ChannelStore store;
    store.applyMeta({{QStringLiteral("current"), QStringLiteral("A")}});
    ChannelPanel panel(&store, nullptr);
    panel.resize(420, 300);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *table = panel.findChild<QTableView *>("channelTable");
    QVERIFY(table);
    auto *header = table->horizontalHeader();
    QTRY_VERIFY(header->length() <= table->viewport()->width());
    const int nameWidth = table->columnWidth(ChannelListModel::NameColumn);
    const int valueWidth = table->columnWidth(ChannelListModel::ValueColumn);
    const int addressWidth = table->columnWidth(ChannelListModel::AddressColumn);
    // 模拟拖动单位列到侧边栏外；其他三列的宽度必须保留。
    header->resizeSection(ChannelListModel::UnitColumn, 1000);
    QCOMPARE(table->columnWidth(ChannelListModel::NameColumn), nameWidth);
    QCOMPARE(table->columnWidth(ChannelListModel::ValueColumn), valueWidth);
    QCOMPARE(table->columnWidth(ChannelListModel::AddressColumn), addressWidth);
    QVERIFY(header->length() <= table->viewport()->width());
    header->resizeSection(ChannelListModel::ValueColumn, 1000);
    QCOMPARE(table->columnWidth(ChannelListModel::NameColumn), nameWidth);
    QVERIFY(header->length() <= table->viewport()->width());
    panel.resize(300, 300);
    QTRY_VERIFY(header->length() <= table->viewport()->width());
    // 重新打开时，过大的历史设置也必须自动收回。
    panel.hide();
    panel.show();
    QTRY_VERIFY(header->length() <= table->viewport()->width());
    settings.setValue("channelList/columnWidths", oldWidths);
}

// 最后一列(单位)把右边剩下的地方补满，表格右边不留一截空白；拖前面的列时先跟单位列要地方
void TestVirtualGraphEditor::unitColumnFillsTheRest()
{
    QSettings settings;
    const auto oldWidths = settings.value("channelList/columnWidths");
    settings.setValue("channelList/columnWidths", QVariantList{60, 56, 80, 40});  // 加起来比表格窄
    settings.sync();  // Windows 上设置在注册表里，sync 了面板读的时候才看得到
    ChannelStore store;
    store.applyMeta({{QStringLiteral("current"), QStringLiteral("A")}});
    ChannelPanel panel(&store, nullptr);
    panel.resize(420, 300);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *table = panel.findChild<QTableView *>("channelTable");
    QVERIFY(table);
    auto *header = table->horizontalHeader();
    QTRY_COMPARE(header->length(), table->viewport()->width());
    const int unit = table->columnWidth(ChannelListModel::UnitColumn);
    QVERIFY(unit > 40);

    // 拖名称和通道之间的分隔线(名称拖窄 20)：只在这两列之间换宽度，数值、单位不动，右边还是满的。
    // 按拖之前实际的宽度算，不假定一开始就是设置里的 60
    const int name = table->columnWidth(ChannelListModel::NameColumn);
    QVERIFY2(name - 20 >= header->minimumSectionSize(), qPrintable(QString::number(name)));
    const int address = table->columnWidth(ChannelListModel::AddressColumn);
    const int value = table->columnWidth(ChannelListModel::ValueColumn);
    header->resizeSection(ChannelListModel::NameColumn, name - 20);
    QCOMPARE(table->columnWidth(ChannelListModel::NameColumn), name - 20);
    QCOMPARE(table->columnWidth(ChannelListModel::AddressColumn), address + 20);
    QCOMPARE(table->columnWidth(ChannelListModel::ValueColumn), value);
    QCOMPARE(table->columnWidth(ChannelListModel::UnitColumn), unit);
    QCOMPARE(header->length(), table->viewport()->width());

    // 拖宽数值列：从紧挨的单位列里拿，单位列最窄也放得下「单位」两个字，不会把表格撑出去
    header->resizeSection(ChannelListModel::ValueColumn, 1000);
    QVERIFY(table->columnWidth(ChannelListModel::UnitColumn) > header->fontMetrics().horizontalAdvance(QStringLiteral("单位")));
    QCOMPARE(table->columnWidth(ChannelListModel::NameColumn), name - 20);
    QCOMPARE(header->length(), table->viewport()->width());

    // 侧边栏变宽、变窄：右边都不留空，也不超出去
    panel.resize(520, 300);
    QTRY_COMPARE(header->length(), table->viewport()->width());
    panel.resize(300, 300);
    QTRY_COMPARE(header->length(), table->viewport()->width());
    settings.setValue("channelList/columnWidths", oldWidths);
}

void TestVirtualGraphEditor::clickingErrorOpensEditor()
{
    ChannelStore store;
    FunctionManager manager(&store);
    manager.setDefinitions({singleFunction("broken", "", Qt::red, constantGraph(1, {graphStep("nofunc")})).toJson()});
    manager.advanceIdleTo(manager.currentTime() + 0.1);
    ChannelPanel panel(&store, &manager);
    panel.resize(420, 450);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *table = panel.findChild<QTableView *>("channelTable");
    bool opened = false;
    QTimer::singleShot(50, &panel, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *error = dialog->findChild<QLabel *>("scriptError");
        opened = error && error->text().contains(QStringLiteral("nofunc"));  // 打开就写出错在哪
        dialog->reject();
    });
    const auto index = table->model()->index(0, ChannelListModel::ValueColumn);
    QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, table->visualRect(index).center());
    QVERIFY(opened);
}

void TestVirtualGraphEditor::scriptErrorIsVisible()
{
    ChannelStore store;
    FunctionManager manager(&store);
    ChannelListModel model(&store);
    model.setFunctions(&manager);
    manager.setDefinitions({singleFunction("bad", "", Qt::red, constantGraph(1, {graphStep("坏")})).toJson()});
    manager.advanceIdleTo(manager.currentTime() + 0.1);
    const auto value = model.index(0, ChannelListModel::ValueColumn);
    QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QStringLiteral("配置有误"));
    QVERIFY(model.data(value, Qt::ToolTipRole).toString().contains(QStringLiteral("第 1 步")));
    QVERIFY(manager.updateFunction(0, singleFunction("fixed", "", Qt::red, constantGraph(7))));
    manager.advanceIdleTo(manager.currentTime() + 0.2);
    QCOMPARE(model.data(value, Qt::DisplayRole).toString(), QString("7"));
}

void TestVirtualGraphEditor::codeRoundTrip()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("A相"), QStringLiteral("V")}});

    VirtualChannelGraphEditor editor(&store);
    editor.resetToDefault();
    const QJsonObject graph = editor.graph();
    QCOMPARE(FunctionGraph::source(graph), QStringLiteral("sine"));

    VirtualChannelGraphEditor other(&store);
    other.setGraph(graph);
    QCOMPARE(other.graph(), graph);

    // 加条件分支也能往返
    auto *enabled = editor.findChild<QCheckBox *>();
    QVERIFY(enabled);
    enabled->setChecked(true);
    const QJsonObject conditional = editor.graph();
    QVERIFY(conditional.value("condition").toObject().value("enabled").toBool());
    VirtualChannelGraphEditor third(&store);
    third.setGraph(conditional);
    QCOMPARE(third.graph(), conditional);

    // 步骤卡片也能往返
    for (QToolButton *button : editor.findChildren<QToolButton *>()) {
        if (button->text().contains(QStringLiteral("添加处理步骤"))) {
            button->click();
            break;
        }
    }
    const QJsonObject withStep = editor.graph();
    QCOMPARE(withStep.value("steps").toArray().size(), 1);
    QCOMPARE(withStep.value("steps").toArray().first().toObject().value("op").toString(), QStringLiteral("+"));
    VirtualChannelGraphEditor fourth(&store);
    fourth.setGraph(withStep);
    QCOMPARE(fourth.graph(), withStep);
}

void TestVirtualGraphEditor::missingInputIsPreserved()
{
    ChannelStore store;
    store.applyMeta({{"A相", "V"}});
    VirtualChannelGraphEditor editor(&store);
    const QJsonObject graph = editor.graph(); // 默认实际通道 A相
    ChannelStore empty;
    VirtualChannelGraphEditor restored(&empty);
    restored.setGraph(graph);
    QCOMPARE(restored.graph(), graph);
    QSignalSpy changed(&restored, &VirtualChannelGraphEditor::graphChanged);
    empty.applyMeta({{"B相", "V"}});
    QCOMPARE(restored.graph(), graph);
    QCOMPARE(changed.count(), 0); // 数据源刷新不能悄悄改掉用户的设置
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
    QCOMPARE(model.separatorRows(), QList<int>{2});
    QCOMPARE(model.channelIndexAt(0), 1);
    QCOMPARE(model.channelIndexAt(1), 2);
    QCOMPARE(model.channelIndexAt(2), -1);
    QCOMPARE(model.channelIndexAt(3), 0);
    QVERIFY(model.setData(model.index(3, ChannelListModel::NameColumn), "renamed V", Qt::EditRole));
    QCOMPARE(store.channel(0).name, QString("renamed V"));
    QCOMPARE(store.channel(1).name, QString("A"));
    // 所有表头统一左对齐，数值列单元格不再右对齐
    for (int col = 0; col < ChannelListModel::ColumnCount; ++col) {
        QCOMPARE(model.headerData(col, Qt::Horizontal, Qt::TextAlignmentRole).toInt(),
                 int(Qt::AlignLeft | Qt::AlignVCenter));
    }
    QVERIFY(!model.data(model.index(0, ChannelListModel::ValueColumn), Qt::TextAlignmentRole).isValid());

    // 静态通道单独一组，在 function 前面，通道那一列按出现先后编号 S0、S1
    store.setStaticValues({{QStringLiteral("模式"), QString()}, {QStringLiteral("故障码"), QString()}}, {1.0f, 2.0f});
    QCOMPARE(model.rowCount(), 7);  // 2 个设备通道 + 标题 + 2 个静态 + 标题 + 1 个 function
    QCOMPARE(model.separatorRows(), (QList<int>{2, 5}));
    QCOMPARE(model.data(model.index(2, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("静态通道 (2)"));
    QCOMPARE(model.data(model.index(5, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("计算通道 (1)"));
    QCOMPARE(store.channel(model.channelIndexAt(3)).name, QStringLiteral("模式"));
    QCOMPARE(model.data(model.index(3, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(), QStringLiteral("S0"));
    QCOMPARE(model.data(model.index(4, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(), QStringLiteral("S1"));
    QCOMPARE(store.channel(model.channelIndexAt(6)).name, QString("renamed V"));

    // 设了 Δt：静态通道那一组最上面多一行只读的「帧间隔」，不是通道
    TimeWindow window(&store);
    model.setTimeWindow(&window);
    QCOMPARE(model.rowCount(), 7);  // 还没设 Δt
    window.setFrameIntervalUs(800.0);
    QCOMPARE(model.rowCount(), 8);
    QVERIFY(model.isIntervalRow(3));
    QCOMPARE(model.channelIndexAt(3), -1);
    QCOMPARE(model.separatorRows(), (QList<int>{2, 6}));
    QCOMPARE(model.data(model.index(3, ChannelListModel::NameColumn), Qt::DisplayRole).toString(), QStringLiteral("帧间隔"));
    QCOMPARE(model.data(model.index(3, ChannelListModel::AddressColumn), Qt::DisplayRole).toString(), QStringLiteral("Δt"));
    QCOMPARE(model.data(model.index(3, ChannelListModel::ValueColumn), Qt::DisplayRole).toString(), QStringLiteral("800"));
    QVERIFY(!model.data(model.index(3, ChannelListModel::ValueColumn), Qt::TextAlignmentRole).isValid());
    QCOMPARE(model.data(model.index(3, ChannelListModel::UnitColumn), Qt::DisplayRole).toString(), QStringLiteral("µs"));
    QVERIFY(!(model.flags(model.index(3, ChannelListModel::NameColumn)) & Qt::ItemIsEditable));
    QVERIFY(!model.setData(model.index(3, ChannelListModel::NameColumn), "x", Qt::EditRole));
    window.setFrameIntervalUs(2000.0);  // 改了：跟着变
    QCOMPARE(model.data(model.index(3, ChannelListModel::ValueColumn), Qt::DisplayRole).toString(), QStringLiteral("2"));
    QCOMPARE(model.data(model.index(3, ChannelListModel::UnitColumn), Qt::DisplayRole).toString(), QStringLiteral("ms"));
    window.setFrameIntervalUs(0.0);  // 取消：这一行没了
    QCOMPARE(model.rowCount(), 7);

    // 「删除全部静态通道」：从后往前删，function 的输出还在，静态通道那一组没了
    for (int i = store.count() - 1; i >= 0; --i) {
        if (store.channel(i).staticChannel)
            store.removeVirtualChannel(i);
    }
    QCOMPARE(store.staticChannelCount(), 0);
    QCOMPARE(model.rowCount(), 4);  // 2 个设备通道 + 标题 + 1 个 function
    QCOMPARE(store.channel(model.channelIndexAt(3)).name, QString("renamed V"));
}

// 删掉一个 function 的输出：波形选的通道跟着往前挪，被删的那个去掉；中间插入时往后挪。
// 整套换定义(读布局、回放)时 FunctionManager 前后各发一次信号，工作台那段时间不挪
void TestVirtualGraphEditor::bindingsFollowRemovedChannels()
{
    ChannelStore store;
    store.applyMeta({{"a", ""}, {"b", ""}});
    FunctionManager functions(&store);
    QVERIFY(addSingle(functions, "f1", "", Qt::red, constantGraph(1)));
    QVERIFY(addSingle(functions, "f2", "", Qt::red, constantGraph(2)));
    TimeWindow window(&store);
    WaveformView view(&store, &window);
    view.setShowAllChannels(false);
    view.setChannelShown(0, true);
    view.setChannelShown(2, true);  // f1
    view.setChannelShown(3, true);  // f2
    QSignalSpy changed(&view, &WaveformView::shownChannelsChanged);

    QVERIFY(functions.removeFunction(0));  // 删 f1(第 2 号)：f2 从 3 挪到 2
    view.channelRemoved(2);
    QCOMPARE(view.shownChannels(), (QList<int>{0, 2}));
    QCOMPARE(changed.size(), 1);
    view.channelInserted(1);
    QCOMPARE(view.shownChannels(), (QList<int>{0, 3}));
    view.channelRemoved(5);  // 跟自己无关：不变，也不发信号
    QCOMPARE(changed.size(), 2);

    // 单通道控件用的小工具：被删的是自己时由控件决定(数值显示保持原编号，开关改成 -1 不跟)
    QCOMPARE(Tile::afterRemoval(4, 2, -1), 3);
    QCOMPARE(Tile::afterRemoval(2, 2, -1), -1);
    QCOMPARE(Tile::afterRemoval(1, 2, -1), 1);
    QCOMPARE(Tile::afterInsertion(2, 2), 3);
    QCOMPARE(Tile::afterInsertion(1, 2), 1);

    QSignalSpy replacing(&functions, &FunctionManager::definitionsReplacing);
    QSignalSpy replaced(&functions, &FunctionManager::definitionsReplaced);
    functions.setDefinitions(functions.functions());
    QCOMPARE(replacing.size(), 1);
    QCOMPARE(replaced.size(), 1);
    QVERIFY(functions.removeFunction(0));  // 平常删 function 不发这两个信号
    QCOMPARE(replacing.size(), 1);
}

// 运行方式：内置运算按信号源定(正弦 → 持续生成、实际通道 → 跟随输入，不显示下拉框)；C++ 插件自己选
void TestVirtualGraphEditor::runModeFollowsGraphSource()
{
    registerSlowTestPlugin();
    ChannelStore store;
    store.applyMeta({{"current", "A"}});
    FunctionManager functions(&store);
    FunctionDialog dialog(&store, &functions);
    dialog.show();
    auto *mode = dialog.findChild<QComboBox *>("functionRunMode");
    auto *text = dialog.findChild<QLabel *>("functionRunModeText");
    auto *source = dialog.findChild<QComboBox *>("virtualSource");
    auto *kind = dialog.findChild<QComboBox *>("functionKind");
    QVERIFY(mode && text && source && kind);
    // 新建默认图形是正弦：持续生成，不能改
    QCOMPARE(mode->currentText(), QStringLiteral("持续生成"));
    QVERIFY(!mode->isVisible());
    QVERIFY(text->isVisible());
    source->setCurrentIndex(source->findData("channel"));
    QCOMPARE(mode->currentText(), QStringLiteral("跟随输入"));

    // 换成 C++ 插件：能选了
    kind->setCurrentIndex(kind->findData(int(FunctionDefinition::Kind::Plugin)));
    emit kind->activated(kind->currentIndex());
    QVERIFY(mode->isVisible());
    mode->setCurrentIndex(1);
    emit mode->activated(1);
    QCOMPARE(mode->currentText(), QStringLiteral("持续生成"));
    auto *plugin = dialog.findChild<QComboBox *>("functionPlugin");
    plugin->setCurrentIndex(plugin->findData(QStringLiteral("slow")));
    dialog.findChild<QPlainTextEdit *>("functionPluginParams")->setPlainText(QStringLiteral("{\"ms\": 0}"));
    dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(functions.functionCount(), 1);
    QVERIFY(functions.definition(0).kind == FunctionDefinition::Kind::Plugin);
    QVERIFY(functions.definition(0).runMode == FunctionDefinition::RunMode::Generate);
    QCOMPARE(functions.definition(0).pluginParams.value("ms").toInt(), 0);

    // 再打开编辑：是插件，下拉框是存下来的方式
    FunctionDialog edit(&store, &functions, 0);
    QCOMPARE(edit.findChild<QComboBox *>("functionKind")->currentData().toInt(), int(FunctionDefinition::Kind::Plugin));
    QCOMPARE(edit.findChild<QComboBox *>("functionRunMode")->currentText(), QStringLiteral("持续生成"));
    QCOMPARE(edit.findChild<QComboBox *>("functionPlugin")->currentData().toString(), QStringLiteral("slow"));
}

// 计算频率：跟随输入时显示，选「每隔几帧」填 10 存成 everyFrames = 10；持续生成时不显示；再打开还是存的值
void TestVirtualGraphEditor::paceSavedFromDialog()
{
    ChannelStore store;
    store.applyMeta({{"current", "A"}});
    FunctionManager functions(&store);
    FunctionDialog dialog(&store, &functions);
    dialog.show();
    auto *mode = dialog.findChild<QComboBox *>("functionRunMode");
    auto *pace = dialog.findChild<QComboBox *>("functionPace");
    auto *value = dialog.findChild<QSpinBox *>("functionPaceValue");
    auto *source = dialog.findChild<QComboBox *>("virtualSource");
    QVERIFY(mode && pace && value && source);
    QVERIFY(!pace->isVisible());  // 新建默认图形是正弦：持续生成，不显示
    source->setCurrentIndex(source->findData("channel"));  // 实际通道：跟随输入
    dialog.findChild<QComboBox *>("virtualInputChannel")->setCurrentText("current");
    QCOMPARE(mode->currentText(), QStringLiteral("跟随输入"));
    QVERIFY(pace->isVisible());
    QVERIFY(!value->isVisible());  // 每一帧都算：不用填数
    pace->setCurrentIndex(pace->findData(1));
    emit pace->activated(pace->currentIndex());
    QVERIFY(value->isVisible());
    value->setValue(10);
    dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(functions.functionCount(), 1);
    QCOMPARE(functions.definition(0).everyFrames, 10);
    QCOMPARE(functions.definition(0).everyMs, 0);

    FunctionDialog edit(&store, &functions, 0);
    edit.show();
    QCOMPARE(edit.findChild<QComboBox *>("functionPace")->currentData().toInt(), 1);
    QCOMPARE(edit.findChild<QSpinBox *>("functionPaceValue")->value(), 10);
    auto *editSource = edit.findChild<QComboBox *>("virtualSource");
    editSource->setCurrentIndex(editSource->findData("sine"));  // 持续生成：计算频率不显示
    QVERIFY(!edit.findChild<QComboBox *>("functionPace")->isVisible());
}

// 「测试」：按用到的通道列输入；低通连点两次状态接着累积，「重置状态」重来；插件多路输出逐个显示
void TestVirtualGraphEditor::examplesCompileAndTry()
{
    ChannelStore store;
    store.applyMeta({{"A相", "A"}, {"B相", "A"}});
    FunctionManager functions(&store);
    FunctionDialog lowPass(&store, &functions);
    lowPass.findChild<VirtualChannelGraphEditor *>()->setGraph(channelGraph("A相", {graphStep("lowPassHz", "10")}));
    auto *lowInputs = lowPass.findChild<QTableWidget *>("functionTryInputs");
    auto *lowResult = lowPass.findChild<QLabel *>("functionTryResult");
    QVERIFY(lowInputs && lowResult);
    QTRY_COMPARE_WITH_TIMEOUT(lowInputs->rowCount(), 1, 3000);
    QCOMPARE(lowInputs->item(0, 0)->text(), QStringLiteral("A相"));
    lowInputs->item(0, 1)->setText("0");
    lowPass.findChild<QPushButton *>("functionTry")->click();  // 第 1 次：y = 0
    lowInputs->item(0, 1)->setText("10");
    lowPass.findChild<QPushButton *>("functionTry")->click();  // 第 2 次：10 Hz 低通、1000 Hz 采样，y ≈ 0.591
    QVERIFY2(lowResult->text().startsWith(QStringLiteral("第 2 次")), qPrintable(lowResult->text()));
    QVERIFY2(lowResult->text().contains(QStringLiteral("= 0.591")), qPrintable(lowResult->text()));
    lowPass.findChild<QPushButton *>("functionTryReset")->click();
    lowPass.findChild<QPushButton *>("functionTry")->click();  // 从头：y = 10
    QVERIFY2(lowResult->text().startsWith(QStringLiteral("第 1 次")), qPrintable(lowResult->text()));
    QVERIFY(lowResult->text().contains(QStringLiteral("= 10")));

    // 插件：两个输入、两路输出
    passFunction("x", {}, {});  // 登记直通插件
    FunctionDialog plugin(&store, &functions);
    auto *kind = plugin.findChild<QComboBox *>("functionKind");
    kind->setCurrentIndex(kind->findData(int(FunctionDefinition::Kind::Plugin)));
    emit kind->activated(kind->currentIndex());
    auto *pluginBox = plugin.findChild<QComboBox *>("functionPlugin");
    pluginBox->setCurrentIndex(pluginBox->findData(QStringLiteral("pass")));
    auto *pluginInputs = plugin.findChild<QTableWidget *>("functionPluginInputs");
    auto *pluginOutputs = plugin.findChild<QTableWidget *>("functionPluginOutputs");
    qobject_cast<QComboBox *>(pluginInputs->cellWidget(0, 0))->setCurrentText("A相");
    plugin.findChildren<QPushButton *>().size();
    for (QPushButton *button : plugin.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("＋ 输入"))
            button->click();
        else if (button->text() == QStringLiteral("＋ 输出"))
            button->click();
    }
    qobject_cast<QComboBox *>(pluginInputs->cellWidget(1, 0))->setCurrentText("B相");
    pluginOutputs->item(0, 0)->setText("甲");
    pluginOutputs->item(0, 1)->setText("A");
    pluginOutputs->item(1, 0)->setText("乙");
    auto *inputs = plugin.findChild<QTableWidget *>("functionTryInputs");
    QTRY_COMPARE_WITH_TIMEOUT(inputs->rowCount(), 2, 3000);
    inputs->item(0, 1)->setText("1.5");
    inputs->item(1, 1)->setText("-2");
    plugin.findChild<QPushButton *>("functionTry")->click();
    auto *result = plugin.findChild<QLabel *>("functionTryResult");
    QVERIFY2(result->text().contains(QStringLiteral("甲 = 1.5 A")) && result->text().contains(QStringLiteral("乙 = -2")),
             qPrintable(result->text()));
    plugin.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(functions.functionCount(), 1);
    QCOMPARE(functions.definition(0).outputs.size(), 2);
    QCOMPARE(functions.definition(0).pluginInputs, (QStringList{"A相", "B相"}));
}

// 改设置时停手一会儿就检查：插件参数不是 JSON 时标红写出原因；改好了显示配置正确
void TestVirtualGraphEditor::syntaxErrorMarkedWhileTyping()
{
    passFunction("x", {}, {});  // 登记直通插件
    ChannelStore store;
    FunctionManager functions(&store);
    FunctionDialog dialog(&store, &functions);
    auto *check = dialog.findChild<QLabel *>("functionCheck");
    auto *kind = dialog.findChild<QComboBox *>("functionKind");
    QVERIFY(check && kind);
    QVERIFY(!check->property("error").toBool());  // 新建的默认正弦
    kind->setCurrentIndex(kind->findData(int(FunctionDefinition::Kind::Plugin)));
    emit kind->activated(kind->currentIndex());
    auto *plugin = dialog.findChild<QComboBox *>("functionPlugin");
    plugin->setCurrentIndex(plugin->findData(QStringLiteral("pass")));
    dialog.findChild<QPlainTextEdit *>("functionPluginParams")->setPlainText("{坏的");
    QTRY_VERIFY_WITH_TIMEOUT(check->property("error").toBool(), 3000);
    QVERIFY2(check->text().contains(QStringLiteral("JSON")), qPrintable(check->text()));
    dialog.findChild<QPlainTextEdit *>("functionPluginParams")->setPlainText("{}");
    QTRY_VERIFY_WITH_TIMEOUT(!check->property("error").toBool(), 3000);

    // 已停用的(以前手写的公式)：打开时显示原代码和说明
    QVERIFY(functions.addFunction(singleFunction("ok", "", Qt::red, constantGraph(1))));
    functions.setDefinitions({retiredFunction("旧", "Ialpha = (2 * A - B - C) / 3").toJson()});
    FunctionDialog retired(&store, &functions, 0);
    auto *old = retired.findChild<QPlainTextEdit *>("functionRetiredCode");
    QVERIFY(old && old->isReadOnly());
    QCOMPARE(old->toPlainText(), QStringLiteral("Ialpha = (2 * A - B - C) / 3"));
    QVERIFY(retired.findChild<QLabel *>("functionRetiredNotice"));
}

// 快捷键：没改过用默认；改了存起来马上通知；清空 = 不要；两项同一个按键时不保存；老版本按名字存的能接上
void TestVirtualGraphEditor::shortcutsSaveAndConflict()
{
    QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
    QCoreApplication::setApplicationName(QStringLiteral("shortcuts"));
    QSettings().clear();

    QHash<QString, QKeySequence> keys = Shortcuts::load();
    QCOMPARE(keys.value("connect"), QKeySequence("Ctrl+Shift+K"));
    QCOMPARE(keys.value("tileCatalog"), QKeySequence("Ctrl+Shift+G"));
    QVERIFY(keys.value("checkUpdates").isEmpty());

    QSignalSpy changed(Shortcuts::notifier(), &Shortcuts::Notifier::changed);
    keys.insert("connect", QKeySequence("F5"));
    keys.insert("pause", QKeySequence());  // 清掉
    Shortcuts::save(keys);
    QCOMPARE(changed.size(), 1);
    keys = Shortcuts::load();
    QCOMPARE(keys.value("connect"), QKeySequence("F5"));
    QVERIFY(keys.value("pause").isEmpty());          // 清掉的不会变回默认
    QCOMPARE(keys.value("clear"), QKeySequence("Ctrl+Shift+L"));

    // 设置页：两项改成同一个按键 → 提示、不保存
    ShortcutDialog dialog(nullptr, true);
    auto *table = dialog.findChild<QTableWidget *>("shortcutTable");
    QVERIFY(table);
    QCOMPARE(table->rowCount(), int(Shortcuts::actions().size()));
    int pauseRow = -1;
    for (int i = 0; i < Shortcuts::actions().size(); ++i) {
        if (Shortcuts::actions().at(i).id == QLatin1String("pause"))
            pauseRow = i;
    }
    QVERIFY(pauseRow >= 0);
    qobject_cast<QKeySequenceEdit *>(table->cellWidget(pauseRow, 1))->setKeySequence(QKeySequence("F5"));
    QString error;
    QVERIFY(!dialog.save(&error));
    QVERIFY2(error.contains(QStringLiteral("同一个快捷键")), qPrintable(error));
    QCOMPARE(changed.size(), 1);
    qobject_cast<QKeySequenceEdit *>(table->cellWidget(pauseRow, 1))->setKeySequence(QKeySequence("F6"));
    QVERIFY(dialog.save(&error));
    QCOMPARE(Shortcuts::load().value("pause"), QKeySequence("F6"));

    // 老版本「只记不生效」时按名字存的：名字对得上的接着用
    QSettings().clear();
    QSettings().setValue("shortcuts", QJsonArray{QJsonObject{{"name", "暂停 / 继续"}, {"key", "F9"}},
                                                 QJsonObject{{"name", "新快捷方式"}, {"key", "F10"}}});
    keys = Shortcuts::load();
    QCOMPARE(keys.value("pause"), QKeySequence("F9"));
    QCOMPARE(keys.value("connect"), QKeySequence("Ctrl+Shift+K"));
    QCOMPARE(keys.value("commandPalette"), QKeySequence("Ctrl+Shift+P"));

    // 加命令面板之前存的设置：暂停还是旧默认 Ctrl+Shift+P 的，让给命令面板
    QSettings().clear();
    QSettings().setValue("shortcuts2", QJsonObject{{"pause", "Ctrl+Shift+P"}, {"connect", "F5"}});
    keys = Shortcuts::load();
    QCOMPARE(keys.value("commandPalette"), QKeySequence("Ctrl+Shift+P"));
    QCOMPARE(keys.value("pause"), QKeySequence("Ctrl+Shift+Space"));
    // 用户特意把别的功能设成 Ctrl+Shift+P：不抢，命令面板先不设键
    QSettings().setValue("shortcuts2", QJsonObject{{"pause", "F9"}, {"record", "Ctrl+Shift+P"}});
    keys = Shortcuts::load();
    QVERIFY(keys.value("commandPalette").isEmpty());
    QCOMPARE(keys.value("record"), QKeySequence("Ctrl+Shift+P"));
    // 新增的控件库快捷键不覆盖用户已经自定义的同一组合键。
    QSettings().setValue("shortcuts2", QJsonObject{{"record", "Ctrl+Shift+G"}});
    keys = Shortcuts::load();
    QVERIFY(keys.value("tileCatalog").isEmpty());
    QCOMPARE(keys.value("record"), QKeySequence("Ctrl+Shift+G"));
    keys.insert("tileCatalog", QKeySequence("F8"));
    Shortcuts::save(keys);
    QCOMPARE(Shortcuts::load().value("tileCatalog"), QKeySequence("F8"));
    QSettings().clear();
}

// 滚轮缩放横轴：暂停时以鼠标那一帧为中心(两边都往鼠标处收)；实时滚动时右边(最新)不动
void TestVirtualGraphEditor::zoomAroundMouseWhenPaused()
{
    ChannelStore store(5000);
    QList<QList<float>> frames;
    for (int i = 0; i < 2000; ++i)
        frames.append(QList<float>{float(i % 50)});
    store.appendFrames(frames);
    TimeWindow window(&store);
    window.setSize(400);
    WaveformView view(&store, &window);
    view.resize(600, 240);
    auto wheel = [&view, &window](double x, int delta) {
        const QPointF pos(x, view.height() / 2.0);
        QWheelEvent event(pos, view.mapToGlobal(pos), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(&view, &event);
        // 滚轮缩放有约 0.2 秒的过渡，等它走完。不按固定时间等：CI 的机器慢，定时器可能晚到
        QTRY_VERIFY_WITH_TIMEOUT(!window.isZooming(), 3000);
    };
    auto edges = [&window] {
        const TimeWindow::Range r = window.currentRange();
        const double left = double(r.first) - r.fraction;
        return std::pair<double, double>(left, left + double(r.count - 1));
    };

    // 实时：右边是最新，放大后右边不动
    auto [liveLeft, liveRight] = edges();
    wheel(300, 120);
    QVERIFY(window.size() < 400);
    QCOMPARE(window.size(), 320);  // 滚一格是 1.25 倍：过渡完正好到 400 / 1.25
    QCOMPARE(edges().second, liveRight);
    Q_UNUSED(liveLeft);

    // 过渡中间：还没到目标(不是一下跳过去)
    const qsizetype beforeSmooth = window.size();
    const QPointF mid(300, view.height() / 2.0);
    QWheelEvent quick(mid, view.mapToGlobal(mid), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&view, &quick);
    // 刚滚完：只定了目标，点数还没变(不是一下跳过去)；之后慢慢变到目标
    QCOMPARE(window.size(), beforeSmooth);
    QVERIFY(window.isZooming());
    QTRY_VERIFY_WITH_TIMEOUT(!window.isZooming(), 3000);
    QCOMPARE(window.size(), qsizetype(std::llround(beforeSmooth / 1.25)));

    // 暂停：鼠标放在中间放大，左右两边都往中间收，中间那一帧不动
    window.setSize(400);
    window.setPaused(true);
    window.scrollBy(600);
    const auto [l1, r1] = edges();
    wheel(view.width() / 2.0, 120);
    const auto [l2, r2] = edges();
    QVERIFY(l2 > l1);   // 左边往右收
    QVERIFY(r2 < r1);   // 右边往左收(以前右边不动)
    const double ratio = (l2 - l1) / ((r1 - l1) - (r2 - l2));  // 由「鼠标那一帧不动」反推鼠标在第几成
    QVERIFY2(ratio > 0.3 && ratio < 0.7, qPrintable(QString::number(ratio)));
    // 缩小回去：鼠标那一帧还在原处
    wheel(view.width() / 2.0, -120);
    const auto [l3, r3] = edges();
    QVERIFY(std::abs((l3 + ratio * (r3 - l3)) - (l1 + ratio * (r1 - l1))) < 1.5);
}

// 只画点：点少(逐点)和点多(降采样，一列一条竖线)都画得出来；跟画连线比，画出来的像素不一样
void TestVirtualGraphEditor::pointsOnlyDraws()
{
    // 测试程序里没有主题配色(背景、默认通道色都是同一个占位色)：用一个指定成绿色的通道，才看得出画了什么
    ChannelStore store(20000);
    const int index = store.addVirtualChannel("v", "", Qt::green);
    for (int i = 0; i < 20000; ++i)
        store.appendVirtualFrame({{index, float(std::sin(i * 0.05))}});
    TimeWindow window(&store);
    WaveformView view(&store, &window);
    view.resize(500, 220);
    view.setChannelShown(index, true);  // 控件默认一个通道都不画(「显示全部」是 WaveformTile 那一层设的)
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    for (qsizetype size : {qsizetype(50), qsizetype(10000)}) {  // 逐点 / 降采样
        window.setSize(size);
        view.setPointsOnly(false);
        const QImage lines = view.grab().toImage();
        view.setPointsOnly(true);
        QVERIFY(view.pointsOnly());
        const QImage points = view.grab().toImage();
        QVERIFY(!points.isNull());
        QVERIFY2(points != lines, qPrintable(QString::number(size)));
    }
}

// Qt 自带按钮的文字：装了翻译器以后全程序都是中文，没装的还是英文
void TestVirtualGraphEditor::standardButtonsInChinese()
{
    StandardButtonText::install(*QCoreApplication::instance());
    QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Yes
                             | QDialogButtonBox::No | QDialogButtonBox::Apply);
    QCOMPARE(buttons.button(QDialogButtonBox::Ok)->text(), QStringLiteral("确定"));
    QCOMPARE(buttons.button(QDialogButtonBox::Cancel)->text(), QStringLiteral("取消"));
    QCOMPARE(buttons.button(QDialogButtonBox::Yes)->text(), QStringLiteral("是(&Y)"));
    QCOMPARE(buttons.button(QDialogButtonBox::No)->text(), QStringLiteral("否(&N)"));
    QCOMPARE(buttons.button(QDialogButtonBox::Apply)->text(), QStringLiteral("应用"));
    // 只认按钮那几句，别的英文不动
    QCOMPARE(QCoreApplication::translate("QLineEdit", "Cancel"), QStringLiteral("Cancel"));
}

// 灯不突变：开灯、关灯都是慢慢变的，熄灭途中颜色不变
void TestVirtualGraphEditor::glowFadesSlowly()
{
    GlowFader glow;
    QVERIFY(!glow.isOn());
    // 不按固定时间等(CI 的机器慢，定时器可能晚到)：看的是「刚设完没变、之后中间值出现过、最后到位」
    glow.setTarget(QColor(Qt::red), false);
    QCOMPARE(glow.level(), 0.0);  // 刚设完还没亮
    bool sawMiddle = false;
    QObject::connect(&glow, &GlowFader::changed, &glow, [&] {
        if (glow.level() > 0.0 && glow.level() < 1.0)
            sawMiddle = true;
    });
    QTRY_COMPARE_WITH_TIMEOUT(glow.level(), 1.0, 5000);
    QVERIFY(sawMiddle);  // 是一点点亮起来的
    QCOMPARE(glow.color(), QColor(Qt::red));

    sawMiddle = false;
    glow.setTarget(QColor(), false);
    QCOMPARE(glow.level(), 1.0);  // 刚设完还亮着
    QTRY_VERIFY_WITH_TIMEOUT(!glow.isOn(), 5000);
    QVERIFY(sawMiddle);  // 是慢慢熄灭的
    QCOMPARE(glow.color(), QColor(Qt::red));  // 熄灭途中颜色不变
}

// 降采样(一屏点比像素多)时实时滚动不闪：新进来几帧后，画面除了整体平移(0 ~ 2 像素)应该一模一样。
// 原来每列各算各的小数位置再取整，个别列会跳到隔壁像素；分组跟着画面左边走时，每列的最小 / 最大值还会变
void TestVirtualGraphEditor::decimatedScrollDoesNotShimmer()
{
    ChannelStore store(200000);
    const int index = store.addVirtualChannel("v", "", Qt::green);
    quint32 seed = 1;
    auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return double(seed >> 8) / double(1 << 24); };
    auto push = [&](int n) { for (int i = 0; i < n; ++i) { double v = rnd() < 0.5 ? 1993.6 : 1994.4; v += (rnd() - 0.5) * 0.2; if (rnd() < 0.002) v = 1992.0; store.appendVirtualFrame({{index, float(v)}}); } };
    push(20000);
    TimeWindow window(&store);
    window.setSize(12905);
    WaveformView view(&store, &window);
    view.resize(700, 300);
    view.setChannelShown(index, true);
    view.setManualYRange(1991.5, 1995.0);  // 纵轴固定：只看横向的闪
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QImage prev = view.grab().toImage();
    const double dpr = prev.devicePixelRatio();
    long total = 0;
    for (int step = 0; step < 40; ++step) {
        push(6);
        const QImage img = view.grab().toImage();
        long best = -1;
        for (int sh = 0; sh <= int(std::ceil(2 * dpr)); ++sh) {
            long diff = 0;
            for (int y = int(30 * dpr); y < int(250 * dpr); ++y)
                for (int x = int(80 * dpr); x < int(650 * dpr); ++x)
                    if (img.pixel(x, y) != prev.pixel(x + sh, y)) ++diff;
            if (best < 0 || diff < best) best = diff;
        }
        total += best;
        prev = img;
    }
    QVERIFY2(total / 40 < 20 * dpr * dpr, qPrintable(QStringLiteral("平均每帧有 %1 个像素在闪").arg(total / 40)));
}

// 纵轴滚轮缩放平滑：滚完只改目标(yMin / yMax 返回目标)，连着滚在目标上累加，画面慢慢靠过去
void TestVirtualGraphEditor::yWheelZoomIsSmooth()
{
    ChannelStore store(1000);
    const int index = store.addVirtualChannel("v", "", Qt::green);
    for (int i = 0; i < 500; ++i)
        store.appendVirtualFrame({{index, float(std::sin(i * 0.05))}});
    TimeWindow window(&store);
    WaveformView view(&store, &window);
    view.resize(500, 220);
    view.setChannelShown(index, true);
    view.setManualYRange(-10.0, 10.0);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    const QImage before = view.grab().toImage();

    // 按住 Alt 在绘图区正中间往上滚两格：以 0 为中心放大两次(每格 1.25 倍)
    const QPointF mid(view.width() / 2.0, view.height() / 2.0);
    const QPointF center = mid;
    for (int i = 0; i < 2; ++i) {
        QWheelEvent event(center, view.mapToGlobal(center), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::AltModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(&view, &event);
    }
    QVERIFY(!view.isAutoY());
    const double span = view.yMax() - view.yMin();
    QVERIFY2(std::abs(span - 20.0 / 1.25 / 1.25) < 0.5, qPrintable(QString::number(span)));  // 两格累加到目标上
    QTRY_VERIFY_WITH_TIMEOUT(view.grab().toImage() != before, 3000);  // 画面跟着变了
}

// 「通道方案」窗口：不接板子也能按代号编辑；保存时写回，现在用的代号马上套到通道上。
// 设了 VELIX_PROFILES_SHOT 时把窗口存成图片看
void TestVirtualGraphEditor::channelProfilesDialog()
{
    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("CH0"), QString()}, {QStringLiteral("CH1"), QString()}});
    store.setAlias(0, QStringLiteral("Ia"));
    ChannelProfiles profiles;
    profiles.switchTo(QStringLiteral("电机板v2"), &store);  // 第一次用代号：Ia 记进去
    profiles.switchTo(QStringLiteral("编码器板"), &store);
    QVERIFY(store.alias(0).isEmpty());

    ChannelProfilesDialog dialog(&profiles, &store);
    auto *list = dialog.findChild<QListWidget *>();
    auto *table = dialog.findChild<QTableWidget *>();
    QVERIFY(list && table);
    QCOMPARE(table->horizontalHeader()->defaultAlignment(), Qt::AlignLeft | Qt::AlignVCenter);
    QCOMPARE(list->count(), 2);
    // 打开时选中现在用的(编码器板)：第 0 路填「角度」，单位 deg
    QCOMPARE(list->currentItem()->data(Qt::UserRole).toString(), QStringLiteral("编码器板"));
    QCOMPARE(table->rowCount(), 2);
    table->item(0, 1)->setText(QStringLiteral("角度"));
    table->item(0, 2)->setText(QStringLiteral("deg"));
    auto *deviceIdEdit = dialog.findChild<QLineEdit *>("templateDeviceId");
    QVERIFY(deviceIdEdit);
    QCOMPARE(deviceIdEdit->text(), QString());
    deviceIdEdit->setText(QStringLiteral("enc-v1"));
    // 换到电机板：编码器板改的先记下；电机板那一行是 Ia
    list->setCurrentRow(0);
    QCOMPARE(list->currentItem()->data(Qt::UserRole).toString(), QStringLiteral("电机板v2"));
    auto *count = dialog.findChild<QSpinBox *>("templateChannelCount");
    QVERIFY(count);
    QCOMPARE(count->value(), 1);
    count->setValue(5);
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("Ia"));
    table->item(1, 1)->setText(QStringLiteral("Ib"));
    if (!qEnvironmentVariableIsEmpty("VELIX_PROFILES_SHOT")) {
        dialog.resize(760, 480);
        dialog.grab().save(qEnvironmentVariable("VELIX_PROFILES_SHOT"));
    }
    dialog.accept();

    QCOMPARE(profiles.profile(QStringLiteral("电机板v2"))->channelCount, 5);
    QCOMPARE(profiles.profile(QStringLiteral("电机板v2"))->names.value(1), QStringLiteral("Ib"));
    QCOMPARE(profiles.profile(QStringLiteral("编码器板"))->names.value(0), QStringLiteral("角度"));
    QCOMPARE(profiles.profile(QStringLiteral("编码器板"))->deviceId, QStringLiteral("enc-v1"));
    QCOMPARE(profiles.resolveTemplateName(QStringLiteral("enc-v1")), QStringLiteral("编码器板"));
    // 现在用的是编码器板：通道上马上是「角度」
    QCOMPARE(profiles.current(), QStringLiteral("编码器板"));
    QCOMPARE(store.channel(0).name, QStringLiteral("角度"));
    QCOMPARE(store.channel(0).unit, QStringLiteral("deg"));
    // 设备之后发电机板：换成刚编辑的
    profiles.switchTo(QStringLiteral("电机板v2"), &store);
    QCOMPARE(store.channel(1).name, QStringLiteral("Ib"));
    // 发独立 #ID 也能切回「编码器板」
    QVERIFY(profiles.switchTo(QStringLiteral("enc-v1"), &store).known);
    QCOMPARE(profiles.current(), QStringLiteral("编码器板"));
    QCOMPARE(store.channel(0).name, QStringLiteral("角度"));
}

void TestVirtualGraphEditor::templateChannelCounts()
{
    ChannelStore store(100);
    store.appendFrames({{1, 2, 3}});
    store.setStaticValues({{"模式", ""}}, {1});
    store.addVirtualChannel("功率", "W", Qt::red);
    store.setAlias(4, "有功功率");
    ChannelProfiles profiles;
    ChannelPanel panel(&store, nullptr);
    panel.setChannelProfiles(&profiles);
    auto *model = panel.findChild<ChannelListModel *>();
    auto *search = panel.findChild<QLineEdit *>("channelSearch");
    auto *table = panel.findChild<QTableView *>("channelTable");
    QVERIFY(model && search && table);
    QSignalSpy counts(&panel, &ChannelPanel::countChanged);
    profiles.setAll({{"小", {{{0, "A"}}, {}, {}, 2}}, {"大", {{}, {}, {}, 16}}}, "小", &store);
    QCOMPARE(counts.last().first().toInt(), 2);
    QCOMPARE(model->separatorRows(), (QList<int>{2, 4}));
    QCOMPARE(model->index(0, ChannelListModel::ValueColumn).data().toString(), QString("—"));
    profiles.selectTemplate("大", &store);
    QCOMPARE(counts.last().first().toInt(), 16);
    QCOMPARE(store.count(), 5);
    QCOMPARE(model->separatorRows(), (QList<int>{16, 18}));
    QCOMPARE(model->index(15, ChannelListModel::AddressColumn).data().toString(), QString("CH15"));
    QVERIFY(model->setData(model->index(15, 0), "电压", Qt::EditRole));
    search->setText("电压");
    QVERIFY(!table->isRowHidden(15));
    QVERIFY(table->isRowHidden(0));
    search->clear();
    profiles.beginConnection(&store);
    QCOMPARE(counts.last().first().toInt(), 3);
    QCOMPARE(model->index(2, ChannelListModel::ValueColumn).data().toString(), QString("3"));
    store.appendFrames({{1, 2}});
    profiles.noteFrameWidth(2);
    QCOMPARE(model->deviceCount(), 2);
    QCOMPARE(store.actualChannelCount(), 3);
    profiles.selectTemplate("小", &store);
    store.appendFrames({{1, 2, 3}});
    profiles.noteFrameWidth(3);
    QCOMPARE(model->deviceCount(), 3);
    profiles.endConnection();
    QCOMPARE(model->deviceCount(), 3);
    QCOMPARE(model->index(2, ChannelListModel::ValueColumn).data().toString(), QString("3"));
    profiles.selectTemplate("大", &store);
    QCOMPARE(model->deviceCount(), 3);
    QCOMPARE(model->index(1, ChannelListModel::ValueColumn).data().toString(), QString("2"));
    QCOMPARE(profiles.displayedChannels(store).channelCount, 3);
    QCOMPARE(store.bufferedFrames(), 3);
    QCOMPARE(store.channel(3).name, QString("模式"));
    QCOMPARE(store.channel(4).name, QString("有功功率"));
    QCOMPARE(store.latestValue(2), 3.0f);
    ChannelProfiles restored;
    restored.fromJson(profiles.toJson());
    QCOMPARE(restored.previewCount(store), 16);
    QCOMPARE(restored.profile("小")->channelCount, 2);
    auto json = ChannelProfiles::exportTemplate("大", *profiles.profile("大"));
    QString name;
    ChannelProfiles::Profile imported;
    json.insert("channelCount", 65);
    QVERIFY(!ChannelProfiles::importTemplate(json, &name, &imported));
    QCOMPARE(imported.channelCount, 0);
    QCOMPARE(json.value("names").toObject().value("15").toString(), QString("电压"));
    json.remove("channelCount");
    json.insert("names", QJsonObject{{"17", "电压"}});  // 旧格式按槽号，包含两个非设备槽
    QVERIFY(ChannelProfiles::importTemplate(json, &name, &imported));
    QCOMPARE(imported.displayCount(store), 16);
}

void TestVirtualGraphEditor::legacyChannelTemplate()
{
    ChannelStore store(100);
    store.applyMeta({{"Ia", "A"}, {"Speed", "rpm"}});
    ChannelProfiles profiles;
    const QJsonObject legacy{{"current", "A"}, {"profiles", QJsonObject{
        {"A", QJsonObject{{"channelCount", 2}, {"names", QJsonObject{{"0", "电流"}}}}},
        {"B", QJsonObject{{"channelCount", 2}}}}}};
    profiles.fromJson(legacy);
    profiles.restoreCurrent(&store);
    ChannelProfilesDialog dialog(&profiles, &store);
    auto *table = dialog.findChild<QTableWidget *>();
    auto *list = dialog.findChild<QListWidget *>();
    QVERIFY(table && list);
    QCOMPARE(table->item(0, 1)->text(), QString("电流"));
    QCOMPARE(table->item(0, 2)->text(), QString("A"));
    QCOMPARE(table->item(1, 1)->text(), QString("Speed"));
    list->setCurrentRow(1);
    QVERIFY(table->item(1, 1)->text().isEmpty());
    dialog.accept();
    QVERIFY(profiles.profile("A")->independent);
    QVERIFY(!profiles.profile("B")->independent);
    store.applyMeta({{"I", "mA"}, {"W", "Hz"}});
    QCOMPARE(store.channel(1).name, QString("Speed"));
    QCOMPARE(store.channel(0).unit, QString("A"));

    profiles.fromJson(legacy);
    profiles.setCsvPreview(true);
    store.setAliases({});
    store.setUnits({});
    store.applyMeta({{"文件列", "V"}});
    ChannelProfilesDialog csvDialog(&profiles, &store);
    csvDialog.accept();
    QVERIFY(!profiles.profile("A")->independent);
    QVERIFY(profiles.profile("A")->units.isEmpty());
    QVERIFY(!profiles.profile("A")->names.contains(1));
}

void TestVirtualGraphEditor::manualTemplateHidesDeviceNames()
{
    ChannelStore store(100);
    ChannelProfiles profiles;
    ChannelPanel panel(&store, nullptr);
    panel.setChannelProfiles(&profiles);
    auto *model = panel.findChild<ChannelListModel *>();
    auto *search = panel.findChild<QLineEdit *>("channelSearch");
    auto *table = panel.findChild<QTableView *>("channelTable");
    QVERIFY(model && search && table);
    profiles.setAll({{"12", {{{0, "a"}, {1, "c"}, {2, "b"}}, {}, "Velix-老板子", 3}}}, {}, &store);
    profiles.beginConnection(&store);
    profiles.receiveDeviceId("Velix-老板子", &store);
    QList<ChannelMeta> channels;
    for (int i = 0; i < 25; ++i)
        channels.append({QString("输入%1").arg(i), "A"});
    store.applyMeta(channels);
    profiles.noteFrameWidth(25);
    QCOMPARE(store.channel(3).name, QString("输入3"));
    profiles.selectTemplate("12", &store);
    QCOMPARE(model->deviceCount(), 25);
    QCOMPARE(store.channel(0).name, QString("a"));
    QCOMPARE(store.channel(1).name, QString("c"));
    QCOMPARE(store.channel(2).name, QString("b"));
    for (int row = 3; row < 25; ++row) {
        QCOMPARE(model->index(row, ChannelListModel::NameColumn).data().toString(), QString("未命名"));
        QCOMPARE(store.channel(row).address, ChannelStore::defaultAddress(row));
        QVERIFY(store.channel(row).unit.isEmpty());
    }
    store.setStaticValues({{"极对数", ""}}, {7});
    store.addVirtualChannel("功率", "W", Qt::red);
    channels[3] = {"转速", "rpm"};
    store.applyMeta(channels);
    QVERIFY(store.channel(3).unnamed());
    QCOMPARE(store.channel(3).deviceName, QString("转速"));
    search->setText("转速");
    QVERIFY(table->isRowHidden(3));
    store.setAlias(0, "Ia");
    profiles.selectAutomatic(&store); // 自动仍匹配同一模板
    QVERIFY(!table->isRowHidden(3));
    QCOMPARE(store.channel(0).name, QString("Ia"));
    QCOMPARE(store.channel(3).name, QString("转速"));
    QCOMPARE(store.channel(3).unit, QString("rpm"));
    profiles.selectTemplate("12", &store);
    profiles.receiveDeviceId("Velix-老板子-无感", &store);
    QVERIFY(store.channel(3).unnamed());
    QCOMPARE(store.channel(25).name, QString("极对数"));
    QCOMPARE(store.channel(26).unit, QString("W"));
    ChannelProfiles restored;
    restored.fromJson(profiles.toJson());
    ChannelStore reconnected(100);
    restored.restoreCurrent(&reconnected);
    reconnected.applyMeta(channels);
    QVERIFY(reconnected.channel(24).unnamed());
    profiles.selectAutomatic(&store); // 最新 ID 无匹配，立即恢复全部设备名称
    QCOMPARE(store.channel(0).name, QString("输入0"));
    QCOMPARE(store.channel(3).unit, QString("rpm"));
    QCOMPARE(profiles.profile("12")->channelCount, 3);
}

void TestVirtualGraphEditor::independentTemplateFields()
{
    ChannelStore store(100);
    store.applyMeta({{"电流", "A"}, {"转速", "rpm"}});
    ChannelProfiles profiles;
    const auto original = ChannelProfiles::snapshot(store);
    profiles.setAll({{"A", original}, {"B", {{}, {}, "board", 1}}}, "A", &store);
    ChannelProfilesDialog dialog(&profiles, &store);
    auto *table = dialog.findChild<QTableWidget *>("channelTemplateTable");
    auto *list = dialog.findChild<QListWidget *>();
    auto *importButton = dialog.findChild<QPushButton *>("importCurrentChannels");
    auto *clear = dialog.findChild<QPushButton *>("clearTemplateFields");
    QVERIFY(table && list && importButton && clear);
    QCOMPARE(table->columnCount(), 3);
    list->setCurrentRow(1);
    QVERIFY(table->item(0, 1)->text().isEmpty());
    importButton->click();
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(1, 1)->text(), QString("转速"));
    QCOMPARE(table->item(1, 2)->text(), QString("rpm"));
    clear->click();
    table->item(0, 1)->setText("Ia");
    dialog.accept();
    profiles.selectTemplate("B", &store);
    QCOMPARE(profiles.profile("B")->deviceId, QString("board"));
    store.applyMeta({{"新电流", "mA"}, {"新转速", "Hz"}, {"功率", "W"}});
    QCOMPARE(store.channel(0).name, QString("Ia"));
    QVERIFY(store.channel(0).unit.isEmpty());
    QVERIFY(store.channel(1).unnamed());
    QVERIFY(store.channel(1).unit.isEmpty());
    QVERIFY(store.channel(2).unnamed());
    QVERIFY(store.channel(2).unit.isEmpty());
    profiles.selectTemplate("A", &store);
    QCOMPARE(store.channel(0).name, QString("电流"));
    QCOMPARE(store.channel(1).unit, QString("rpm"));
    QVERIFY(!profiles.profile("B")->names.contains(2));
    profiles.selectTemplate("B", &store);
    ChannelProfiles restored;
    restored.fromJson(profiles.toJson());
    ChannelStore other(100);
    restored.restoreCurrent(&other);
    other.applyMeta({{"X", "Y"}, {"Z", "V"}});
    QCOMPARE(other.channel(0).name, QString("Ia"));
    QVERIFY(other.channel(1).unnamed());
    QVERIFY(other.channel(0).unit.isEmpty());
    restored.selectAutomatic(&other);
    QCOMPARE(other.channel(1).name, QString("Z"));
    QCOMPARE(other.channel(0).unit, QString("Y"));
}

void TestVirtualGraphEditor::newChannelTemplateOffline()
{
    ChannelStore store(100);
    ChannelProfiles profiles;
    profiles.setAll({{"原模板", {{{0, "电流"}}, {{0, "A"}}, "board", 8}}}, "原模板", &store);
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QTimer::singleShot(1000, dialog, &QDialog::reject);
        auto *name = dialog->findChild<QLineEdit *>("templateName");
        auto *table = dialog->findChild<QTableWidget *>();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(name && table && buttons);
        QCOMPARE(table->rowCount(), 8);
        QCOMPARE(table->item(0, 1)->text(), QString("电流"));
        auto *count = dialog->findChild<QSpinBox *>("templateChannelCount");
        QVERIFY(count);
        count->setValue(12);
        QCOMPARE(table->rowCount(), 12);
        name->setText(" 新模板 ");
        table->item(0, 1)->setText("母线电流");
        table->item(7, 1)->setText("温度");
        buttons->button(QDialogButtonBox::Save)->click();
    });
    ChannelProfilesDialog::createTemplate(&profiles, &store, nullptr);
    QCOMPARE(profiles.current(), QString("新模板"));
    QCOMPARE(profiles.profile("新模板")->channelCount, 12);
    QCOMPARE(profiles.profile("原模板")->names.value(0), QString("电流"));
    QCOMPARE(profiles.profile("原模板")->deviceId, QString("board"));
    QVERIFY(profiles.profile("新模板")->deviceId.isEmpty());
    store.ensureActualChannels(10);
    QCOMPARE(store.channel(0).name, QString("母线电流"));
    QCOMPARE(store.channel(7).name, QString("温度"));
    QCOMPARE(store.channel(9).name, QString("CH9"));
}

void TestVirtualGraphEditor::channelTemplates()
{
    ChannelStore store(100);
    store.applyMeta({{"CH0", ""}, {"Speed", "rpm"}});
    store.setAlias(0, "电流");
    store.setUnit(0, "A");
    ChannelProfiles profiles;
    ChannelPanel panel(&store, nullptr);
    panel.setChannelProfiles(&profiles);
    auto *button = panel.findChild<QToolButton *>("channelTemplateButton");
    QVERIFY(button && button->menu());
    QCOMPARE(panel.templateButton(), button);
    QCOMPARE(button->property("empty").toBool(), true);
    auto *menu = button->menu();
    QMetaObject::invokeMethod(menu, "aboutToShow");
    QVERIFY(menu->actions().size() >= 2);
    auto enterName = [](const QString &name) {
        QTimer::singleShot(0, [name] {
            auto *input = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            QVERIFY(input);
            input->setTextValue(name);
            input->accept();
        });
    };
    auto findMenuAction = [menu](const QString &text) -> QAction * {
        for (QAction *action : menu->actions()) {
            if (action->text() == text)
                return action;
        }
        return nullptr;
    };
    QAction *saveAction = findMenuAction(QStringLiteral("新建模板…"));
    QVERIFY(saveAction);
    QVERIFY(!findMenuAction(QStringLiteral("当前通道另存为模板…")));
    profiles.receiveDeviceId("board-a-id", &store);
    store.setStaticValues({{"状态", ""}}, {1});
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QTimer::singleShot(1000, dialog, &QDialog::reject);
        auto *name = dialog->findChild<QLineEdit *>("templateName");
        auto *table = dialog->findChild<QTableWidget *>();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(name && table && buttons);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 1)->text(), QString("电流"));
        QCOMPARE(table->item(0, 2)->text(), QString("A"));
        QCOMPARE(table->columnCount(), 3);
        QCOMPARE(table->horizontalHeaderItem(1)->text(), QString("通道名称"));
        QVERIFY(!(table->item(1, 0)->flags() & Qt::ItemIsEditable));
        QVERIFY(table->item(1, 1)->flags() & Qt::ItemIsEditable);
        QCOMPARE(table->item(1, 1)->text(), QString("Speed"));
        QCOMPARE(table->item(1, 2)->text(), QString("rpm"));
        QVERIFY(!buttons->button(QDialogButtonBox::Save)->isEnabled());
        name->setText("Board A");
        if (!qEnvironmentVariableIsEmpty("VELIX_NEW_TEMPLATE_SHOT"))
            dialog->grab().save(qEnvironmentVariable("VELIX_NEW_TEMPLATE_SHOT"));
        buttons->button(QDialogButtonBox::Save)->click();
    });
    saveAction->trigger();
    QVERIFY(!profiles.autoFollow());
    QCOMPARE(profiles.current(), QString("Board A"));
    QCOMPARE(button->property("empty").toBool(), false);
    QVERIFY(button->text().contains("Board A"));
    QVERIFY(button->toolTip().contains("Board A"));
    auto snapshot = profiles.all().value("Board A");
    QCOMPARE(snapshot.names.value(0), QString("电流"));
    QCOMPARE(snapshot.deviceId, QString("board-a-id"));
    QCOMPARE(snapshot.units.value(1), QString("rpm"));
    QCOMPARE(snapshot.names.value(1), QString("Speed"));
    store.applyMeta({{"Ia", "A"}, {"Velocity", "m/s"}});
    QCOMPARE(store.channel(1).name, QString("Speed"));
    QCOMPARE(store.channel(1).unit, QString("rpm"));
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QTimer::singleShot(1000, dialog, &QDialog::reject);
        auto *name = dialog->findChild<QLineEdit *>("templateName");
        auto *table = dialog->findChild<QTableWidget *>();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        auto *clear = dialog->findChild<QPushButton *>("clearTemplateFields");
        QVERIFY(name && table && buttons && clear);
        name->setText(" Board A ");
        QVERIFY(!buttons->button(QDialogButtonBox::Save)->isEnabled());
        clear->click();
        QVERIFY(table->item(0, 1)->text().isEmpty());
        QVERIFY(table->item(0, 2)->text().isEmpty());
        QCOMPARE(table->item(0, 0)->text(), QString("CH0"));
        dialog->reject();
    });
    saveAction->trigger();
    QCOMPARE(store.channel(0).name, QString("电流"));
    QCOMPARE(profiles.ids().size(), 1);

    snapshot.deviceId = QStringLiteral("board-a-id");
    QString id;
    ChannelProfiles::Profile loaded;
    const auto doc = QJsonDocument(ChannelProfiles::exportTemplate("Board A", snapshot));
    auto json = QJsonDocument::fromJson(doc.toJson()).object();
    QVERIFY(ChannelProfiles::importTemplate(json, &id, &loaded));
    QCOMPARE(id, QString("Board A"));
    QCOMPARE(loaded.channelCount, 2);
    QCOMPARE(loaded.names, snapshot.names);
    QCOMPARE(loaded.units, snapshot.units);
    QCOMPARE(loaded.deviceId, QString("board-a-id"));
    json.insert("units", QJsonObject{{"99999999", "V"}});
    QVERIFY(!ChannelProfiles::importTemplate(json, &id, &loaded));
    QVERIFY(!ChannelProfiles::importTemplate({}, &id, &loaded));

    ChannelProfilesDialog dialog(&profiles, &store);
    auto *table = dialog.findChild<QTableWidget *>();
    auto *copy = dialog.findChild<QPushButton *>("copyChannelTemplate");
    auto *apply = dialog.findChild<QPushButton *>("applyChannelTemplate");
    auto *deviceIdEdit = dialog.findChild<QLineEdit *>("templateDeviceId");
    QVERIFY(table && copy && apply && deviceIdEdit);
    deviceIdEdit->setText(QStringLiteral("board-a-id"));
    enterName("Board B");
    copy->click();
    QCOMPARE(deviceIdEdit->text(), QString());  // 复制模板时不继承原模板的 deviceId
    table->item(0, 1)->setText("电压");
    table->item(0, 2)->setText("V");
    apply->click();
    dialog.accept();
    QCOMPARE(profiles.current(), QString("Board B"));
    QCOMPARE(store.channel(0).name, QString("电压"));
    QCOMPARE(store.channel(0).unit, QString("V"));
    QCOMPARE(profiles.profile("Board A")->names.value(0), QString("电流"));
    QCOMPARE(profiles.profile("Board A")->deviceId, QString("board-a-id"));
    QMetaObject::invokeMethod(menu, "aboutToShow");
    QAction *boardAAction = findMenuAction(QStringLiteral("Board A"));
    QVERIFY(boardAAction);
    boardAAction->trigger();
    QCOMPARE(store.channel(0).name, QString("电流"));
    QCOMPARE(store.channel(0).unit, QString("A"));
    profiles.receiveDeviceId("unknown", &store);
    QCOMPARE(profiles.current(), QString("Board A"));
    QMetaObject::invokeMethod(menu, "aboutToShow");
    QAction *automatic = findMenuAction(QStringLiteral("自动"));
    QVERIFY(automatic && !automatic->isChecked());
    QVERIFY(!findMenuAction(QStringLiteral("不使用模板")));
    automatic->trigger();
    QVERIFY(profiles.autoFollow());
    QVERIFY(profiles.current().isEmpty());
    QCOMPARE(button->text(), QStringLiteral("自动"));
    QCOMPARE(store.channel(0).name, QString("Ia"));
    QCOMPARE(profiles.profile("Board A")->names.value(0), QString("电流"));
    profiles.receiveDeviceId("board-a-id", &store);
    QCOMPARE(button->text(), QStringLiteral("自动 · Board A"));
    QMetaObject::invokeMethod(menu, "aboutToShow");
    boardAAction = findMenuAction(QStringLiteral("Board A"));
    QVERIFY(boardAAction && !boardAAction->isChecked());
    boardAAction->trigger();
    QCOMPARE(profiles.current(), QString("Board A"));
    QVERIFY(!profiles.autoFollow());
    ChannelProfiles restored;
    restored.fromJson(profiles.toJson());
    QCOMPARE(restored.current(), QString("Board A"));
    QVERIFY(!restored.autoFollow());
    QCOMPARE(restored.profile("Board A")->deviceId, QString("board-a-id"));
    // 老格式不含 autoFollow 字段时默认开启
    QJsonObject legacyJson = profiles.toJson();
    legacyJson.remove("autoFollow");
    ChannelProfiles legacyRestored;
    legacyRestored.fromJson(legacyJson);
    QVERIFY(legacyRestored.autoFollow());
    restored.setCsvPreview(true);
    store.setAliases({});
    restored.capture(store);
    QCOMPARE(restored.profile("Board A")->names.value(0), QString("电流"));
    QVERIFY(restored.switchTo("Board B", &store).known);
    QCOMPARE(store.channel(0).name, QString("电压"));
    QVERIFY(restored.switchTo("board-a-id", &store).known);
    QCOMPARE(restored.current(), QString("Board A"));
    QCOMPARE(store.channel(0).name, QString("电流"));

    const QString longName = QStringLiteral("Velix-非常非常长的电机控制器通道模板名称-2026");
    auto all = profiles.all();
    all.insert(longName, ChannelProfiles::snapshot(store));
    profiles.setAll(all, longName, &store);
    QWidget host;
    auto *row = new QHBoxLayout(&host);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(button);
    host.resize(110, 28);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    panel.updateTemplateButton();
    QVERIFY(button->text() != longName);
    QVERIFY(button->toolTip().contains(longName));
}

QTEST_MAIN(TestVirtualGraphEditor)
// 协议设置：静态帧、波形帧的认帧字节、说明行前缀在表单里改，保存出来的定义跟改的一样。
// 设了 VELIX_PROTOCOL_SHOT 时把窗口存成图片看
void TestVirtualGraphEditor::customProtocolStaticFrames()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("drive");
    definition.header = QByteArray::fromHex("AA55");
    definition.length.frameLength = 6;
    definition.matchOffset = 2;
    definition.matchBytes = QByteArray::fromHex("01");
    definition.fields = {CustomField{QStringLiteral("I"), QStringLiteral("A"), CustomFieldType::Int16, CustomEndianness::Little, 3, 0.01, 0.0}};
    CustomStaticFrame statics;
    statics.matchOffset = 2;
    statics.matchBytes = QByteArray::fromHex("02");
    statics.fields = {CustomField{QStringLiteral("模式"), QString(), CustomFieldType::UInt8, CustomEndianness::Little, 3, 1.0, 0.0}};
    definition.staticFrames = {statics};
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));

    CustomProtocolDialog dialog(QJsonArray{definition.toJson()});
    auto *waveMatch = dialog.findChild<QLineEdit *>(QStringLiteral("waveMatch"));
    auto *addStatic = dialog.findChild<QPushButton *>(QStringLiteral("addStaticFrame"));
    auto *prefixStatic = dialog.findChild<QLineEdit *>(QStringLiteral("prefixStatic"));
    QVERIFY(waveMatch && addStatic && prefixStatic);
    QCOMPARE(waveMatch->text(), QStringLiteral("01"));
    QCOMPARE(prefixStatic->text(), QStringLiteral("#VAL"));

    // 再加一种静态帧：默认紧跟帧头(第 2 字节)、等于 02，跟第一种撞了，改成 03、字段改名
    addStatic->click();
    auto *staticGroup = dialog.findChild<QGroupBox *>(QStringLiteral("staticFrames"));
    QVERIFY(staticGroup);
    const QList<QTableWidget *> tables = staticGroup->findChildren<QTableWidget *>();
    QCOMPARE(tables.size(), 2);
    QVERIFY(!dialog.commit(&error));  // 两种认帧字节一样：保存不了
    QVERIFY2(error.contains(QStringLiteral("一样")), qPrintable(error));
    QList<QLineEdit *> matches;
    for (QLineEdit *edit : staticGroup->findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("例如 02"))
            matches << edit;
    }
    QCOMPARE(matches.size(), 2);
    matches.last()->setText(QStringLiteral("03"));
    tables.last()->item(0, 0)->setText(QStringLiteral("故障码"));
    prefixStatic->setText(QStringLiteral("STAT:"));

    if (!qEnvironmentVariableIsEmpty("VELIX_PROTOCOL_SHOT")) {
        dialog.resize(1000, 900);
        dialog.show();
        auto *scroll = dialog.findChild<QScrollArea *>();
        QVERIFY(scroll);
        QApplication::processEvents();
        scroll->ensureWidgetVisible(staticGroup, 0, 0);
        QApplication::processEvents();
        dialog.grab().save(qEnvironmentVariable("VELIX_PROTOCOL_SHOT"));
    }

    QVERIFY2(dialog.commit(&error), qPrintable(error));
    const QJsonArray saved = dialog.protocols();
    QCOMPARE(saved.size(), 1);
    const CustomProtocolDefinition result = CustomProtocolDefinition::fromJson(saved.first().toObject(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(result.matchBytes, QByteArray::fromHex("01"));
    QCOMPARE(result.staticFrames.size(), 2);
    QCOMPARE(result.staticFrames.at(1).matchBytes, QByteArray::fromHex("03"));
    QCOMPARE(result.staticFrames.at(1).fields.first().name, QStringLiteral("故障码"));
    QCOMPARE(result.staticFrames.at(0).fields.first().name, QStringLiteral("模式"));
    QCOMPARE(result.descriptors.statics, QStringLiteral("STAT:"));
}

// 波形最高刷新率：按屏幕刷新的整数分之一画(节奏均匀)，0 = 跟屏幕一样
void TestVirtualGraphEditor::waveformFrameDivisor()
{
    QCOMPARE(Smoothing::frameDivisor(144.0, 0), 1);
    QCOMPARE(Smoothing::frameDivisor(144.0, 60), 3);   // 48 Hz
    QCOMPARE(Smoothing::frameDivisor(120.0, 60), 2);
    QCOMPARE(Smoothing::frameDivisor(60.0, 60), 1);
    QCOMPARE(Smoothing::frameDivisor(60.05, 60), 1);   // 60.05 Hz 的屏幕不算超
    QCOMPARE(Smoothing::frameDivisor(144.0, 120), 2);  // 72 Hz
    QCOMPARE(Smoothing::frameDivisor(180.0, 30), 6);
    QCOMPARE(Smoothing::frameDivisor(0.0, 60), 1);     // 不知道屏幕刷新率
    QCOMPARE(Smoothing::frameDivisor(50.0, 60), 1);
}

#include "tst_virtualgrapheditor.moc"

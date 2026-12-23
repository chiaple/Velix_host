// 参数表：列出通道和当前值、双击当前值填数按模板发(用设备给的名字)、只列选的通道、导出 / 从文件写入、保存再读回
#include <QHeaderView>
#include <QLabel>
#include "comm/modbussource.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTableWidget>
#include <QMenu>
#include <QTimer>
#include <QApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QTest>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "ui/parametertile.h"

class TestParameterTile : public QObject
{
    Q_OBJECT
private slots:
    void modbusEditHint();
    void listsAndWrites();
    void typingIsNotOverwritten();
    void chromeHiddenUntilHover();
    void fileRoundTrip();
    void saveAndLoad();
    void formats();
    void notes();
    void latestValidValue();
    void readErrors();
    void addressColumn();
    void searchesAndMonitorsReadOnly();
    void columnWidths();
    void hiddenTimerDefersUntilShown();
};

static ChannelStore *makeStore()
{
    auto *store = new ChannelStore(100);
    store->applyMeta({{QStringLiteral("Kp"), QString()}, {QStringLiteral("Speed"), QStringLiteral("rpm")}});
    store->appendFrames({{1.5f, 1200.0f}});
    return store;
}

void TestParameterTile::modbusEditHint()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    store->setAddresses({"45426", "45427"});
    ParameterTile tile("params", store.get());
    ModbusConfig cfg;
    cfg.addressBase = 1;
    Modbus::Point p;
    p.address = 5425;
    p.name = "Kp";
    p.function = Modbus::Function::HoldingRegisters;
    p.type = Modbus::ValueType::UInt16;
    p.scale = -0.1;
    p.offset = 10;
    cfg.points = {p};
    tile.activeModbusConfig = [&] { return cfg; };
    tile.loadJson(QJsonObject());
    tile.resize(600, 300);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *table = tile.findChild<QTableWidget *>();
    QVERIFY(table->item(0, 2)->toolTip().isEmpty());
    const auto index = table->model()->index(0, 2);
    table->setCurrentIndex(index);
    table->edit(index);
    QLabel *hint = nullptr;
    for (auto *label : tile.findChildren<QLabel *>())
        if (label->text().contains("写入范围")) hint = label;
    QVERIFY(hint);
    QVERIFY(hint->text().contains("45426"));
    QVERIFY(hint->text().contains("地址 5426"));
    QVERIFY(hint->text().contains("-6543.5 ～ 10"));
    auto *editor = table->findChild<QLineEdit *>();
    QVERIFY(editor);
    QTest::keyClick(editor, Qt::Key_Escape);
    QTRY_VERIFY(hint->text().isEmpty());
}

void TestParameterTile::listsAndWrites()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    store->setAlias(0, QStringLiteral("比例系数"));  // 用户改了显示名：发的还是设备的名字
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", "\n"}, {"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->rowCount(), 2);
    // 名称、通道、当前值、单位、备注：没有「新值」「写入」两列了
    QCOMPARE(table->columnCount(), 5);
    QCOMPARE(table->horizontalHeaderItem(4)->text(), QStringLiteral("备注"));  // 备注放最后
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("比例系数"));  // 名字只放名字(地址另有一列)
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("1.5"));
    QCOMPARE(table->item(1, 3)->text(), QStringLiteral("rpm"));
    QVERIFY(table->item(0, 2)->flags() & Qt::ItemIsEditable);              // 双击当前值就能填要写入的数
    QVERIFY(!(table->item(0, 0)->flags() & Qt::ItemIsEditable));
    QVERIFY(!(table->item(0, 1)->flags() & Qt::ItemIsEditable));
    QVERIFY(!(table->item(0, 3)->flags() & Qt::ItemIsEditable));

    QSignalSpy sent(&tile, &Tile::commandRequested);
    // 在格子里填完提交(回车 / 点到别处)：按模板发出去，${name} 用设备的名字
    table->item(0, 2)->setText(QStringLiteral("2.25"));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("W Kp 2.25\n"));

    // 填空的不发
    table->item(0, 2)->setText(QString());
    QCOMPARE(sent.size(), 1);

    // 下一轮刷新把设备发来的当前值填回去；当前值跟着通道变
    store->appendFrames({{2.0f, 1300.0f}});
    tile.refresh();
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("2.0"));

    // 只列选的通道、换命令模板
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", false}, {"channels", QJsonArray{1}},
                                                       {"command", "SET ${name}=${value}"}, {"lineEnding", ""}}}});
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("Speed"));
    table->item(0, 2)->setText(QStringLiteral("1500"));
    QCOMPARE(sent.last().at(0).toByteArray(), QByteArray("SET Speed=1500"));
}

// 正在格子里打字时，定时刷新不能把打的字冲掉(重建表格会把正在编辑的格子删掉)
void TestParameterTile::typingIsNotOverwritten()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    tile.resize(600, 300);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));

    const QModelIndex index = table->model()->index(0, 2);
    table->setCurrentIndex(index);
    table->edit(index);  // 跟双击一样，打开格子里的编辑框
    QVERIFY(table->findChild<QLineEdit *>() != nullptr);
    store->appendFrames({{7.0f, 1800.0f}});
    tile.refresh();
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("1.5"));  // 没被刷成 7.0
}

// 名字、✕ 和顶上那条渐变毛玻璃平时不显示(那一行留给表格)，鼠标在顶上停半秒才出来；挪到表格中间又藏起来
void TestParameterTile::chromeHiddenUntilHover()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject());
    QCOMPARE(tile.titleMode(), Tile::ChromeMode::Hover);  // 默认不常驻
    QCOMPARE(tile.controlsMode(), Tile::ChromeMode::Hover);
    tile.move(0, 0);
    tile.resize(600, 300);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    // 把真鼠标挪到屏幕右下角：它要是停在这个控件里，控件里"看鼠标位置"的定时器会一直把手动给的计时冲掉，
    // 下面这些断言就不稳定了
    if (QScreen *screen = QGuiApplication::primaryScreen())
        QCursor::setPos(screen->availableGeometry().bottomRight() - QPoint(4, 4));
    QTest::qWait(200);
    auto *glass = tile.findChild<QWidget *>(QStringLiteral("topGlass"));
    QVERIFY(glass);
    QVERIFY(!glass->isVisible());

    // 鼠标移进来先不显示(基类默认是一移进来就显示)
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(&tile, &enter);
    QCOMPARE(tile.chromeOpacity(), 0.0);
    QVERIFY(!glass->isVisible());
    // 停掉"看鼠标位置"的定时器：后面直接给位置，测试里不真的移鼠标
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&tile, &leave);

    // 停在顶上那一条：先记下位置，停住不动够半秒，名字、✕ 和毛玻璃才一起出来
    tile.updateChromeHover(QPoint(10, 6));
    tile.updateChromeHover(QPoint(10, 6));
    QTRY_VERIFY_WITH_TIMEOUT(tile.chromeOpacity() > 0.9, 3000);
    QVERIFY(glass->isVisible());

    // 挪到表格中间：又藏起来，顶上那一条还给表格
    tile.updateChromeHover(QPoint(10, 200));
    QTRY_VERIFY_WITH_TIMEOUT(tile.chromeOpacity() < 0.01, 3000);
    QVERIFY(!glass->isVisible());

    // 在顶上一直在动：不算停住，一直不显示(否则 500ms 一到就会亮)
    for (int step = 0; step < 12; ++step) {
        tile.updateChromeHover(QPoint(10 + step * 6, 6));  // 每 90ms 挪几像素
        QTest::qWait(90);
    }
    QCOMPARE(tile.chromeOpacity(), 0.0);
    QVERIFY(!glass->isVisible());
}

void TestParameterTile::fileRoundTrip()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", "\n"}}}});
    const QJsonObject file = tile.exportValues();
    const QJsonArray params = file.value("params").toArray();
    QCOMPARE(params.size(), 2);
    QCOMPARE(params.at(0).toObject().value("name").toString(), QStringLiteral("Kp"));
    QCOMPARE(params.at(1).toObject().value("value").toDouble(), 1200.0);

    QString error;
    const QList<QByteArray> commands = tile.commandsFromFile(file, &error);
    QCOMPARE(commands, (QList<QByteArray>{"W Kp 1.5\n", "W Speed 1200\n"}));
    QVERIFY(tile.commandsFromFile(QJsonObject{{"foo", 1}}, &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(tile.commandsFromFile(QJsonObject{{"params", QJsonArray{QJsonObject{{"name", "a"}}}}}, &error).isEmpty());
    // 值写成字符串也行(线圈的 ON / OFF 这种)
    QCOMPARE(tile.commandsFromFile(QJsonObject{{"params", QJsonArray{QJsonObject{{"name", "Run"}, {"value", "1"}}}}},
                                   &error),
             (QList<QByteArray>{"W Run 1\n"}));
}

void TestParameterTile::saveAndLoad()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", false}, {"channels", QJsonArray{1}},
                                                       {"command", "P ${name} ${value}"}, {"decimals", 2}}}});
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("showAll").toBool(), false);
    QCOMPARE(saved.value("channels").toArray(), QJsonArray{1});
    QCOMPARE(saved.value("command").toString(), QStringLiteral("P ${name} ${value}"));
    // 刚添加的(没设置)：全部通道、Modbus 的写法
    ParameterTile fresh(QStringLiteral("f"), store.get());
    fresh.loadJson(QJsonObject());
    QCOMPARE(fresh.rows(), (QList<int>{0, 1}));
    QCOMPARE(fresh.commandFor(QStringLiteral("a"), QStringLiteral("1")), QStringLiteral("W a 1"));
}

void TestParameterTile::formats()
{
    using F = ParameterTile::Format;
    QCOMPARE(ParameterTile::formatValue(1.5, F::Decimal, 2), QStringLiteral("1.50"));
    QCOMPARE(ParameterTile::formatValue(255, F::Hex, 2), QStringLiteral("0x00FF"));
    QCOMPARE(ParameterTile::formatValue(-1, F::Hex, 2), QStringLiteral("0xFFFF"));       // 16 位补码
    QCOMPARE(ParameterTile::formatValue(70000, F::Hex, 2), QStringLiteral("0x00011170")); // 超过 16 位按 32 位
    QCOMPARE(ParameterTile::formatValue(5, F::Binary, 0), QStringLiteral("0000 0000 0000 0101"));
    QCOMPARE(ParameterTile::formatValue(1.5, F::Hex, 1), QStringLiteral("1.5"));          // 不是整数：照十进制
    QCOMPARE(ParameterTile::formatValue(std::nan(""), F::Hex, 1), QStringLiteral("—"));
}

// 备注：最后一列，只有这一列(和当前值)能改；按设备给的名字记住，通道重新列、存布局再读回都还在；导出文件里带着；写命令不受影响
void TestParameterTile::notes()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", ""}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->horizontalHeaderItem(4)->text(), QStringLiteral("备注"));
    QVERIFY(table->isColumnHidden(4));
    QMenu menu;
    tile.fillHeaderMenu(&menu);
    QAction *noteAction = nullptr;
    for (QAction *action : menu.actions()) {
        if (action->text() == QStringLiteral("显示备注列"))
            noteAction = action;
    }
    QVERIFY(noteAction && noteAction->isCheckable() && !noteAction->isChecked());
    noteAction->trigger();
    QVERIFY(!table->isColumnHidden(4));
    QVERIFY(table->item(0, 4)->flags() & Qt::ItemIsEditable);
    QVERIFY(!(table->item(0, 0)->flags() & Qt::ItemIsEditable));
    QVERIFY(!(table->item(0, 3)->flags() & Qt::ItemIsEditable));

    table->item(1, 4)->setText(QStringLiteral(" 电机转速 "));  // 跟用户在格子里改完一样，会发 itemChanged
    QCOMPARE(tile.note(QStringLiteral("Speed")), QStringLiteral("电机转速"));
    tile.refresh();  // 刷新当前值不会把备注弄丢
    QCOMPARE(table->item(1, 4)->text(), QStringLiteral(" 电机转速 "));

    // 设备重发 #CH(通道整个重新列)：备注还在
    store->reset();
    store->applyMeta({{QStringLiteral("Kp"), QString()}, {QStringLiteral("Speed"), QStringLiteral("rpm")}});
    store->appendFrames({{1.0f, 2.0f}});
    tile.refresh();
    QCOMPARE(table->item(1, 4)->text(), QStringLiteral("电机转速"));

    const QJsonObject exported = tile.exportValues();
    QCOMPARE(exported.value("params").toArray().at(1).toObject().value("note").toString(), QStringLiteral("电机转速"));
    QString error;
    QCOMPARE(tile.commandsFromFile(exported, &error).at(1), QByteArray("W Speed 2"));

    // 存进布局再读回
    ParameterTile other(QStringLiteral("o"), store.get());
    other.loadJson(tile.toJson());
    QCOMPARE(other.note(QStringLiteral("Speed")), QStringLiteral("电机转速"));
    QCOMPARE(other.findChild<QTableWidget *>()->item(1, 4)->text(), QStringLiteral("电机转速"));
    QVERIFY(!other.findChild<QTableWidget *>()->isColumnHidden(4));

    // 旧布局里只有 notes 没有 showNote 时，有备注会自动显示备注列
    ParameterTile legacy(QStringLiteral("l"), store.get());
    legacy.loadJson(QJsonObject{{"settings", QJsonObject{{"notes", QJsonObject{{"Speed", "转速"}}}}}});
    QVERIFY(!legacy.findChild<QTableWidget *>()->isColumnHidden(4));

    // 清空就是不要备注了
    table->item(1, 4)->setText(QString());
    QVERIFY(tile.note(QStringLiteral("Speed")).isEmpty());
    QVERIFY(!tile.toJson().value("settings").toObject().value("notes").toObject().contains("Speed"));
}

// 连续丢帧超过缓冲容量仍保留显示，原始数据和导出不补值。
void TestParameterTile::readErrors()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    auto *value = table->item(0, 2);
    const auto color = value->data(Qt::ForegroundRole);
    const auto tip = value->toolTip();
    store->appendFrames({{NAN, NAN}});
    QCOMPARE(store->displayValue(0, 0, 1), 1.5f);
    QCOMPARE(store->displayValue(1, 0, 1), 1200.f);
    store->setReadErrors({"超时", ""});
    store->appendFrames(QList<QList<float>>(120, {NAN, 1250.f}));
    tile.refresh();
    QCOMPARE(value->text(), QString("1.5"));
    QCOMPARE(value->toolTip(), tip);
    QCOMPARE(value->data(Qt::ForegroundRole), color);
    QCOMPARE(table->item(1, 2)->text(), QString("1250.0"));
    QVERIFY(std::isnan(store->latestValue(0)));
    QVERIFY(std::isnan(store->displayValue(0, 1, 1)));
    QCOMPARE(tile.exportValues().value("params").toArray().size(), 1);
    store->setReadErrors({});
    const float batch[] = {2.f, NAN, NAN, NAN};
    store->appendFlatFrames(batch, 2, 2);
    tile.refresh();
    QCOMPARE(value->text(), QString("2.0"));
    QCOMPARE(table->item(1, 2)->text(), QString("1250.0"));
    store->clear();
    QVERIFY(std::isnan(store->displayValue(0)));
}

void TestParameterTile::latestValidValue()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    const float nan = std::numeric_limits<float>::quiet_NaN();
    store->appendFrames({{nan, nan}, {nan, nan}});
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("1.5"));
    QCOMPARE(tile.exportValues().value("params").toArray().size(), 2);
}

// 地址单独一列(Modbus 寄存器)，跟名字分开；没有地址的连接方式这一列藏起来
void TestParameterTile::addressColumn()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile plain(QStringLiteral("p"), store.get());
    plain.loadJson(QJsonObject());
    // 不是 Modbus：地址列照样在，是第几路(CH0)
    QVERIFY(!plain.findChild<QTableWidget *>()->isColumnHidden(1));
    QCOMPARE(plain.findChild<QTableWidget *>()->item(0, 1)->text(), QStringLiteral("CH0"));

    store->setAddresses({QStringLiteral("45404"), QStringLiteral("45405")});
    store->setAlias(0, QStringLiteral("A相"));
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject());
    auto *table = tile.findChild<QTableWidget *>();
    QVERIFY(!table->isColumnHidden(1));
    QCOMPARE(table->horizontalHeaderItem(0)->text(), QStringLiteral("名称"));
    QCOMPARE(table->horizontalHeaderItem(1)->text(), QStringLiteral("通道"));
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("A相"));
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("45404"));
    QCOMPARE(table->item(1, 1)->text(), QStringLiteral("45405"));
    store->setAddressLabels({{"45404", "5404"}, {"45405", "5405"}});
    QCOMPARE(table->item(0, 1)->text(), QString("5404"));
    store->setAddressLabels({{"45404", "5403"}, {"45405", "5404"}});
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("A相"));
    QCOMPARE(table->item(0, 1)->text(), QString("5403"));
    QCOMPARE(table->item(1, 1)->text(), QString("5404"));

    // 名字就是地址(按地址范围添加的点)：名字那一格不重复写地址
    std::unique_ptr<ChannelStore> modbus(new ChannelStore(100));
    modbus->setAddresses({QStringLiteral("45404")});
    modbus->applyMeta({{QStringLiteral("45404"), QString()}});
    modbus->appendFrames({{1.0f}});
    ParameterTile unnamed(QStringLiteral("u"), modbus.get());
    unnamed.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", ""}}}});
    auto *unnamedTable = unnamed.findChild<QTableWidget *>();
    QCOMPARE(unnamedTable->item(0, 0)->text(), QStringLiteral("未命名"));
    QCOMPARE(unnamedTable->item(0, 1)->text(), QStringLiteral("45404"));
    QCOMPARE(unnamed.commandFor(QStringLiteral("45404"), QStringLiteral("7")), QStringLiteral("W 45404 7"));

    // 顶部抽屉里的「写入其他参数」行：平时收起，填入内容时自动展开，填不在表里的地址也能写
    QLineEdit *directAddress = nullptr;
    QLineEdit *directValue = nullptr;
    for (QLineEdit *edit : unnamed.findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("名称或通道"))
            directAddress = edit;
        else if (edit->placeholderText() == QStringLiteral("值"))
            directValue = edit;
    }
    QVERIFY(directAddress && directValue);
    QVERIFY(!directAddress->isVisibleTo(&unnamed));
    QSignalSpy sent(&unnamed, &Tile::commandRequested);
    directAddress->setText(QStringLiteral("40101"));
    QVERIFY(directAddress->isVisibleTo(&unnamed));
    directValue->setText(QStringLiteral("5"));
    emit directValue->returnPressed();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("W 40101 5"));
}

void TestParameterTile::searchesAndMonitorsReadOnly()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("监看"), store.get());
    auto *table = tile.findChild<QTableWidget *>();
    auto *search = tile.findChild<QLineEdit *>(QStringLiteral("parameterSearch"));
    QVERIFY(table && search);
    tile.loadJson(QJsonObject{{"chrome", QJsonObject{{"title", "always"}, {"controls", "always"}}}});
    tile.resize(600, 320);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QVERIFY(!search->isVisible());
    const int widthBefore = table->viewport()->width();

    QLineEdit *directValue = nullptr;
    for (QLineEdit *edit : tile.findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("值"))
            directValue = edit;
    }
    QVERIFY(directValue);
    QVERIFY(!directValue->isVisible());

    auto sendWheel = [&](int dy) {
        const QPointF center = table->viewport()->rect().center();
        QWheelEvent wheel(center, table->viewport()->mapToGlobal(center.toPoint()), QPoint(), QPoint(0, dy),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(table->viewport(), &wheel);
    };
    sendWheel(120);
    QTRY_VERIFY(search->isVisible() && directValue->isVisible()
                && search->height() >= search->sizeHint().height() - 1);
    QCOMPARE(table->viewport()->width(), widthBefore);
    QVERIFY(search->mapTo(&tile, QPoint(0, 0)).y() < table->mapTo(&tile, QPoint(0, 0)).y());
    QVERIFY(directValue->mapTo(&tile, QPoint(0, 0)).y() < table->mapTo(&tile, QPoint(0, 0)).y());
    QCOMPARE(tile.childAt(search->mapTo(&tile, QPoint(search->width() / 2, search->height() / 2))), search);

    search->setText(QStringLiteral("ch1"));
    QVERIFY(table->isRowHidden(0));
    QVERIFY(!table->isRowHidden(1));
    store->setAddresses({QStringLiteral("40001"), QStringLiteral("40002")});
    store->setAlias(0, QStringLiteral("比例系数"));
    search->setText(QStringLiteral("40001"));
    QVERIFY(!table->isRowHidden(0));
    QVERIFY(table->isRowHidden(1));
    search->setText(QStringLiteral("比例"));
    QVERIFY(!table->isRowHidden(0));
    QVERIFY(table->isRowHidden(1));
    search->clear();
    QVERIFY(!table->isRowHidden(1));

    sendWheel(-120);
    QTRY_VERIFY(!search->isVisible());

    // 无值时在表格上按 Esc 也能收起；有值时按 Esc 收起且保留已填内容
    sendWheel(120);
    QTRY_VERIFY(search->isVisible());
    QTest::keyClick(table, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());

    sendWheel(120);
    QTRY_VERIFY(search->isVisible());
    search->setText(QStringLiteral("ch1"));
    QTest::keyClick(search, Qt::Key_Escape);
    QTRY_VERIFY(!search->isVisible());
    QCOMPARE(search->text(), QStringLiteral("ch1"));
    search->clear();
    QVERIFY(table->item(0, 2)->flags() & Qt::ItemIsEditable);

    // 收起搜索框的那一下向下滚轮不带动列表滚动，等搜索框完全收起后再继续滚列表
    QList<ChannelMeta> many;
    for (int i = 0; i < 12; ++i)
        many.append({QStringLiteral("P%1").arg(i), QString()});
    store->applyMeta(many);
    tile.refresh();
    tile.resize(600, 220);
    QTRY_VERIFY(table->verticalScrollBar()->maximum() > 0);
    sendWheel(120);
    QTRY_VERIFY(search->isVisible() && search->height() >= search->sizeHint().height() - 1);
    QCOMPARE(table->verticalScrollBar()->value(), 0);
    sendWheel(-120);
    QCOMPARE(table->verticalScrollBar()->value(), 0);
    QTRY_VERIFY(!search->isVisible());
    QCOMPARE(table->verticalScrollBar()->value(), 0);
    sendWheel(-120);
    QVERIFY(table->verticalScrollBar()->value() > 0);
}

// 列宽自己拖：拖过的存进布局再读回；没拖过不存
void TestParameterTile::columnWidths()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject());
    QVERIFY(tile.toJson().value("settings").toObject().value("columnWidths").toArray().isEmpty());
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->horizontalHeader()->sectionResizeMode(0), QHeaderView::Interactive);

    table->horizontalHeader()->resizeSection(0, 150);  // 跟用户拖分隔线一样
    const QJsonArray saved = tile.toJson().value("settings").toObject().value("columnWidths").toArray();
    QCOMPARE(saved.size(), 5);
    QCOMPARE(saved.at(0).toInt(), 150);

    ParameterTile other(QStringLiteral("o"), store.get());
    other.loadJson(tile.toJson());
    auto *otherTable = other.findChild<QTableWidget *>();
    QCOMPARE(otherTable->columnWidth(0), 150);
    other.resize(600, 300);
    other.show();
    QVERIFY(QTest::qWaitForWindowExposed(&other));
    QTRY_COMPARE(otherTable->horizontalHeader()->length(), otherTable->viewport()->width());
    other.resize(280, 300);
    QTRY_COMPARE(otherTable->horizontalHeader()->length(), otherTable->viewport()->width());
    QVERIFY(otherTable->columnWidth(3)
            > otherTable->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("单位")));

    // 恢复默认列宽(右键表头的菜单项)：拖过的不要了，不再存。
    // 菜单内容用 fillHeaderMenu 建，不真的弹菜单：macOS 上是系统原生菜单，CI 机器上一弹就关，测试里拿不到
    auto *header = table->horizontalHeader();
    QVERIFY(header->contextMenuPolicy() == Qt::CustomContextMenu);
    QMenu menu;
    tile.fillHeaderMenu(&menu);
    bool found = false;
    for (QAction *action : menu.actions()) {
        if (action->text() == QStringLiteral("恢复默认列宽")) {
            found = true;
            action->trigger();
        }
    }
    QVERIFY(found);
    QVERIFY(tile.toJson().value("settings").toObject().value("columnWidths").toArray().isEmpty());
    QCOMPARE(table->columnWidth(0), 80);
}

void TestParameterTile::hiddenTimerDefersUntilShown()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    auto *table = tile.findChild<QTableWidget *>();
    const QString oldValue = table->item(0, 2)->text();
    store->appendFrames({{9.0f, 1800.0f}});
    QTest::qWait(250);
    QCOMPARE(table->item(0, 2)->text(), oldValue);
    tile.resize(900, 400); tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QCOMPARE(table->item(0, 2)->text().toDouble(), 9.0);
    tile.hide(); store->appendFrames({{10.0f, 2000.0f}});
    QTest::qWait(250);
    QCOMPARE(table->item(0, 2)->text().toDouble(), 9.0);
    tile.show();
    QCOMPARE(table->item(0, 2)->text().toDouble(), 10.0);
}

QTEST_MAIN(TestParameterTile)
#include "tst_parametertile.moc"

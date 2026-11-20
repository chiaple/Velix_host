// 参数表：列出通道和当前值、填新值按模板发(用设备给的名字)、只列选的通道、导出 / 从文件写入、保存再读回
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QMenu>
#include <QTimer>
#include <QApplication>
#include <QTest>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "ui/parametertile.h"

class TestParameterTile : public QObject
{
    Q_OBJECT
private slots:
    void listsAndWrites();
    void fileRoundTrip();
    void saveAndLoad();
    void formats();
    void notes();
    void latestValidValue();
    void addressColumn();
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

void TestParameterTile::listsAndWrites()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    store->setAlias(0, QStringLiteral("比例系数"));  // 用户改了显示名：发的还是设备的名字
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", "\n"}, {"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("比例系数"));  // 名字只放名字(地址另有一列)
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("1.5"));
    QCOMPARE(table->item(1, 4)->text(), QStringLiteral("rpm"));

    QSignalSpy sent(&tile, &Tile::commandRequested);
    auto *edit = qobject_cast<QLineEdit *>(table->cellWidget(0, 5));
    auto *write = qobject_cast<QPushButton *>(table->cellWidget(0, 6));
    QVERIFY(edit && write);
    write->click();  // 没填：不发
    QCOMPARE(sent.size(), 0);
    edit->setText(QStringLiteral("2.25"));
    write->click();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("W Kp 2.25\n"));
    // 回车也发
    edit->setText(QStringLiteral("3"));
    emit edit->returnPressed();
    QCOMPARE(sent.at(1).at(0).toByteArray(), QByteArray("W Kp 3\n"));

    // 当前值跟着通道变；设备重发 #CH 时填了一半的新值留着
    store->appendFrames({{2.0f, 1300.0f}});
    tile.refresh();
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("2.0"));
    store->applyMeta({{QStringLiteral("Kp"), QString()}, {QStringLiteral("Speed"), QStringLiteral("rpm")}});
    tile.refresh();
    QCOMPARE(qobject_cast<QLineEdit *>(table->cellWidget(0, 5))->text(), QStringLiteral("3"));

    // 只列选的通道、换命令模板
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", false}, {"channels", QJsonArray{1}},
                                                       {"command", "SET ${name}=${value}"}, {"lineEnding", ""}}}});
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("Speed"));
    qobject_cast<QLineEdit *>(table->cellWidget(0, 5))->setText(QStringLiteral("1500"));
    qobject_cast<QPushButton *>(table->cellWidget(0, 6))->click();
    QCOMPARE(sent.last().at(0).toByteArray(), QByteArray("SET Speed=1500"));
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

// 备注：只有这一列能改；按设备给的名字记住，通道重新列、存布局再读回都还在；导出文件里带着；写命令不受影响
void TestParameterTile::notes()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"lineEnding", ""}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->horizontalHeaderItem(2)->text(), QStringLiteral("备注"));
    QVERIFY(table->item(0, 2)->flags() & Qt::ItemIsEditable);
    QVERIFY(!(table->item(0, 0)->flags() & Qt::ItemIsEditable));
    QVERIFY(!(table->item(0, 3)->flags() & Qt::ItemIsEditable));

    table->item(1, 2)->setText(QStringLiteral(" 电机转速 "));  // 跟用户在格子里改完一样，会发 itemChanged
    QCOMPARE(tile.note(QStringLiteral("Speed")), QStringLiteral("电机转速"));
    tile.refresh();  // 刷新当前值不会把备注弄丢
    QCOMPARE(table->item(1, 2)->text(), QStringLiteral(" 电机转速 "));

    // 设备重发 #CH(通道整个重新列)：备注还在
    store->reset();
    store->applyMeta({{QStringLiteral("Kp"), QString()}, {QStringLiteral("Speed"), QStringLiteral("rpm")}});
    store->appendFrames({{1.0f, 2.0f}});
    tile.refresh();
    QCOMPARE(table->item(1, 2)->text(), QStringLiteral("电机转速"));

    const QJsonObject exported = tile.exportValues();
    QCOMPARE(exported.value("params").toArray().at(1).toObject().value("note").toString(), QStringLiteral("电机转速"));
    QString error;
    QCOMPARE(tile.commandsFromFile(exported, &error).at(1), QByteArray("W Speed 2"));

    // 存进布局再读回
    ParameterTile other(QStringLiteral("o"), store.get());
    other.loadJson(tile.toJson());
    QCOMPARE(other.note(QStringLiteral("Speed")), QStringLiteral("电机转速"));
    QCOMPARE(other.findChild<QTableWidget *>()->item(1, 2)->text(), QStringLiteral("电机转速"));

    // 清空就是不要备注了
    table->item(1, 2)->setText(QString());
    QVERIFY(tile.note(QStringLiteral("Speed")).isEmpty());
    QVERIFY(!tile.toJson().value("settings").toObject().value("notes").toObject().contains("Speed"));
}

// 最后几帧是空值(持续生成的 function 补的帧)：显示最近一个有效值，导出也用它
void TestParameterTile::latestValidValue()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    const float nan = std::numeric_limits<float>::quiet_NaN();
    store->appendFrames({{nan, nan}, {nan, nan}});
    ParameterTile tile(QStringLiteral("t"), store.get());
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"decimals", 1}}}});
    auto *table = tile.findChild<QTableWidget *>();
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("1.5"));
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
    // 不是 Modbus：「写其他参数」那一行照样在
    bool otherRow = false;
    for (QLineEdit *edit : plain.findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("名称或通道")) {
            otherRow = true;
            QVERIFY(edit->isVisibleTo(&plain));
        }
    }
    QVERIFY(otherRow);
    // 设置里关掉就藏起来
    plain.loadJson(QJsonObject{{"settings", QJsonObject{{"showOther", false}}}});
    for (QLineEdit *edit : plain.findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("名称或通道"))
            QVERIFY(!edit->isVisibleTo(&plain));
    }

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

    // 写其他参数那一行：Modbus 下提示填地址，填不在表里的地址也能写
    QLineEdit *directAddress = nullptr;
    QLineEdit *directValue = nullptr;
    for (QLineEdit *edit : unnamed.findChildren<QLineEdit *>()) {
        if (edit->placeholderText() == QStringLiteral("名称或通道"))
            directAddress = edit;
        else if (edit->placeholderText() == QStringLiteral("值"))
            directValue = edit;
    }
    QVERIFY(directAddress && directValue);
    QVERIFY(directAddress->isVisibleTo(&unnamed));
    QSignalSpy sent(&unnamed, &Tile::commandRequested);
    directAddress->setText(QStringLiteral("40101"));
    directValue->setText(QStringLiteral("5"));
    emit directValue->returnPressed();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("W 40101 5"));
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
    QCOMPARE(saved.size(), 7);
    QCOMPARE(saved.at(0).toInt(), 150);

    ParameterTile other(QStringLiteral("o"), store.get());
    other.loadJson(tile.toJson());
    QCOMPARE(other.findChild<QTableWidget *>()->columnWidth(0), 150);

    // 恢复默认列宽(右键表头的菜单项)：拖过的不要了，不再存
    auto *header = table->horizontalHeader();
    QVERIFY(header->contextMenuPolicy() == Qt::CustomContextMenu);
    bool found = false;
    QTimer::singleShot(0, [&found] {
        // macOS 上右键菜单是系统原生菜单，activePopupWidget() 拿不到；对应的 QMenu 对象还在顶层窗口里
        QList<QMenu *> menus;
        if (auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget()))
            menus << popup;
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            if (auto *menu = qobject_cast<QMenu *>(widget); menu && !menus.contains(menu))
                menus << menu;
        }
        for (QMenu *menu : std::as_const(menus)) {
            for (QAction *action : menu->actions()) {
                if (!found && action->text() == QStringLiteral("恢复默认列宽")) {
                    found = true;
                    action->trigger();
                    menu->close();
                }
            }
        }
    });
    emit header->customContextMenuRequested(QPoint(5, 5));
    QVERIFY(found);
    QVERIFY(tile.toJson().value("settings").toObject().value("columnWidths").toArray().isEmpty());
    QCOMPARE(table->columnWidth(0), 80);
}

void TestParameterTile::hiddenTimerDefersUntilShown()
{
    std::unique_ptr<ChannelStore> store(makeStore());
    ParameterTile tile(QStringLiteral("t"), store.get());
    auto *table = tile.findChild<QTableWidget *>();
    const QString oldValue = table->item(0, 3)->text();
    store->appendFrames({{9.0f, 1800.0f}});
    QTest::qWait(250);
    QCOMPARE(table->item(0, 3)->text(), oldValue);
    tile.resize(900, 400); tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QCOMPARE(table->item(0, 3)->text().toDouble(), 9.0);
    tile.hide(); store->appendFrames({{10.0f, 2000.0f}});
    QTest::qWait(250);
    QCOMPARE(table->item(0, 3)->text().toDouble(), 9.0);
    tile.show();
    QCOMPARE(table->item(0, 3)->text().toDouble(), 10.0);
}

QTEST_MAIN(TestParameterTile)
#include "tst_parametertile.moc"

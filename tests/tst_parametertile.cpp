// 参数表：列出通道和当前值、填新值按模板发(用设备给的名字)、只列选的通道、导出 / 从文件写入、保存再读回
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTest>

#include "data/channelstore.h"
#include "ui/parametertile.h"

class TestParameterTile : public QObject
{
    Q_OBJECT
private slots:
    void listsAndWrites();
    void fileRoundTrip();
    void saveAndLoad();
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
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("比例系数"));
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("1.5"));
    QCOMPARE(table->item(1, 2)->text(), QStringLiteral("rpm"));

    QSignalSpy sent(&tile, &Tile::commandRequested);
    auto *edit = qobject_cast<QLineEdit *>(table->cellWidget(0, 3));
    auto *write = qobject_cast<QPushButton *>(table->cellWidget(0, 4));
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
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("2.0"));
    store->applyMeta({{QStringLiteral("Kp"), QString()}, {QStringLiteral("Speed"), QStringLiteral("rpm")}});
    tile.refresh();
    QCOMPARE(qobject_cast<QLineEdit *>(table->cellWidget(0, 3))->text(), QStringLiteral("3"));

    // 只列选的通道、换命令模板
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", false}, {"channels", QJsonArray{1}},
                                                       {"command", "SET ${name}=${value}"}, {"lineEnding", ""}}}});
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("Speed"));
    qobject_cast<QLineEdit *>(table->cellWidget(0, 3))->setText(QStringLiteral("1500"));
    qobject_cast<QPushButton *>(table->cellWidget(0, 4))->click();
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

QTEST_MAIN(TestParameterTile)
#include "tst_parametertile.moc"

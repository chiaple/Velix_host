// 按钮控件绑定侧边栏指令：发绑定的指令、指令改了跟着变、按钮文字跟指令名字、十六进制、
// 保存再读回、老布局(没有 commandId)照旧发自己填的命令
#include <QJsonObject>
#include <QJsonArray>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>

#include "data/commandstore.h"
#include "automation/automationstore.h"
#include "ui/buttontile.h"

class TestButtonTile : public QObject
{
    Q_OBJECT
private slots:
    void sendsBoundCommandAndFollowsEdits();
    void hexCommand();
    void saveAndLoadKeepsBinding();
    void oldLayoutUsesOwnCommand();
    void runsBoundFlow();
};

static QPushButton *buttonOf(ButtonTile &tile)
{
    return tile.findChild<QPushButton *>(QStringLiteral("commandButton"));
}

void TestButtonTile::sendsBoundCommandAndFollowsEdits()
{
    CommandStore commands;
    Command stop;
    stop.name = QStringLiteral("停止");
    stop.content = QStringLiteral("STOP");
    stop.lineEnding = "\n";
    const QString id = commands.add(stop);

    ButtonTile tile(QStringLiteral("t"), &commands);
    // label 空 = 显示指令名字
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"label", ""}, {"commandId", id}}}});
    QPushButton *button = buttonOf(tile);
    QVERIFY(button);
    QCOMPARE(button->text(), QStringLiteral("停止"));

    QSignalSpy sent(&tile, &Tile::commandRequested);
    button->click();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("STOP\n"));

    // 侧边栏里改了指令的名字和内容：按钮上的字和发的都跟着变
    Command edited = commands.at(0);
    edited.name = QStringLiteral("急停");
    edited.content = QStringLiteral("ESTOP");
    commands.update(0, edited);
    QCOMPARE(button->text(), QStringLiteral("急停"));
    button->click();
    QCOMPARE(sent.size(), 2);
    QCOMPARE(sent.at(1).at(0).toByteArray(), QByteArray("ESTOP\n"));
}

void TestButtonTile::hexCommand()
{
    CommandStore commands;
    Command hex;
    hex.name = QStringLiteral("复位");
    hex.content = QStringLiteral("AA 55 01");
    hex.format = Command::Format::Hex;
    const QString id = commands.add(hex);

    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"label", "RST"}, {"commandId", id}}}});
    QCOMPARE(buttonOf(tile)->text(), QStringLiteral("RST"));  // 自己写了文字就用自己的
    QSignalSpy sent(&tile, &Tile::commandRequested);
    buttonOf(tile)->click();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("\xAA\x55\x01", 3));
}

void TestButtonTile::saveAndLoadKeepsBinding()
{
    CommandStore commands;
    Command ping;
    ping.name = QStringLiteral("Ping");
    ping.content = QStringLiteral("PING");
    const QString id = commands.add(ping);

    ButtonTile first(QStringLiteral("t"), &commands);
    first.loadJson(QJsonObject{{"settings", QJsonObject{{"label", ""}, {"commandId", id}}}});
    const QJsonObject saved = first.toJson();

    ButtonTile second(QStringLiteral("t"), &commands);
    second.loadJson(saved);
    QSignalSpy sent(&second, &Tile::commandRequested);
    buttonOf(second)->click();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("PING\r\n"));
}

void TestButtonTile::oldLayoutUsesOwnCommand()
{
    CommandStore commands;
    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"label", "开"}, {"command", "ON"}, {"lineEnding", "\n"}}}});
    QCOMPARE(buttonOf(tile)->text(), QStringLiteral("开"));
    QSignalSpy sent(&tile, &Tile::commandRequested);
    buttonOf(tile)->click();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("ON\n"));
}

void TestButtonTile::runsBoundFlow()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"flows", QJsonArray{QJsonObject{{"id", "start_test"},
        {"name", "启动测试"}, {"steps", QJsonArray{QJsonObject{{"type", "log"}, {"message", "开始"}}}}}}}};
    QVERIFY(automation.load(config, nullptr, &errors));
    CommandStore commands;
    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.setAutomationStore(&automation);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"label", ""}, {"flowId", "start_test"}}}});
    QCOMPARE(buttonOf(tile)->text(), QStringLiteral("启动测试"));
    QSignalSpy flow(&tile, &ButtonTile::flowRequested);
    QSignalSpy command(&tile, &Tile::commandRequested);
    buttonOf(tile)->click();
    QCOMPARE(flow.size(), 1);
    QCOMPARE(flow.first().first().toString(), QStringLiteral("start_test"));
    QVERIFY(command.isEmpty());
    QCOMPARE(tile.toJson().value("settings").toObject().value("flowId").toString(), QStringLiteral("start_test"));
}

QTEST_MAIN(TestButtonTile)
#include "tst_buttontile.moc"

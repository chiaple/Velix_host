// 按钮控件绑定侧边栏指令：发绑定的指令、指令改了跟着变、按钮文字跟指令名字、十六进制、
// 保存再读回、老布局(没有 commandId)照旧发自己填的命令
#include <QJsonObject>
#include <QJsonArray>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>
#include <QTimer>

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
    void triggerPhasesAndReleaseOutside();
    void separateReleaseBindingAndSettings();
    void semanticTonePersistsAndAppliesProperty();
    void operatePressesWithoutDialogs();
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

void TestButtonTile::triggerPhasesAndReleaseOutside()
{
    for (const QString &mode : {QStringLiteral("release"), QStringLiteral("press"), QStringLiteral("both")}) {
        ButtonTile tile(QStringLiteral("t"));
        tile.loadJson({{"settings", QJsonObject{{"trigger", mode}, {"command", "ON"}, {"lineEnding", "\n"},
                                              {"releaseCommand", "OFF"}, {"releaseEnding", "\n"}}}});
        tile.resize(260, 130); tile.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tile));
        auto *button = buttonOf(tile);
        QSignalSpy sent(&tile, &Tile::commandRequested);
        QSignalSpy dragged(&tile, &Tile::handleDragStarted);
        QTest::mousePress(button, Qt::LeftButton);
        QCOMPARE(sent.size(), mode == QLatin1String("release") ? 0 : 1);
        QTest::mouseRelease(button, Qt::LeftButton);
        QCOMPARE(sent.size(), mode == QLatin1String("both") ? 2 : 1);
        QCOMPARE(sent.first().first().toByteArray(), QByteArray("ON\n"));
        if (mode == QLatin1String("both")) QCOMPARE(sent.last().first().toByteArray(), QByteArray("OFF\n"));
        sent.clear();
        if (mode != QLatin1String("release")) {
            QTest::mousePress(button, Qt::LeftButton);
            QTest::mouseMove(button, QPoint(-20, -20));
            QCOMPARE(sent.size(), 1); // 移出按钮不能提前执行松开指令。
            QCOMPARE(dragged.size(), 0); // 按下即发时，按钮不能兼作拖动把手。
            QTest::mouseRelease(button, Qt::LeftButton, Qt::NoModifier, QPoint(-20, -20));
            QCOMPARE(sent.size(), mode == QLatin1String("both") ? 2 : 1);
        }
        sent.clear();
        button->click();
        QCOMPARE(sent.size(), mode == QLatin1String("both") ? 2 : 1); // 程序调用也保持成对。
        sent.clear();
        button->setFocus();
        QTest::keyPress(button, Qt::Key_Space);
        QCOMPARE(sent.size(), mode == QLatin1String("release") ? 0 : 1);
        QTest::keyRelease(button, Qt::Key_Space);
        QCOMPARE(sent.size(), mode == QLatin1String("both") ? 2 : 1);
        if (mode == QLatin1String("both")) {
            sent.clear();
            QTest::mousePress(button, Qt::LeftButton);
            button->setEnabled(false);
            QCOMPARE(sent.size(), 2); // 按住时被禁用也要结束这次按压。
            QTest::mouseRelease(button, Qt::LeftButton);
            QCOMPARE(sent.size(), 2);
        }
    }
}

void TestButtonTile::separateReleaseBindingAndSettings()
{
    CommandStore commands;
    Command off; off.name = QStringLiteral("停"); off.content = QStringLiteral("AA 01"); off.format = Command::Format::Hex;
    const QString id = commands.add(off);
    struct EditableButton : ButtonTile { using ButtonTile::ButtonTile; using ButtonTile::openSettings; } tile(QStringLiteral("t"), &commands);
    tile.loadJson({{"settings", QJsonObject{{"trigger", "both"}, {"command", "ON"}, {"releaseCommandId", id}}}});
    ButtonTile restored(QStringLiteral("copy"), &commands);
    restored.loadJson(tile.toJson());
    QSignalSpy sent(&restored, &Tile::commandRequested);
    buttonOf(restored)->click();
    QCOMPARE(sent.size(), 2);
    QCOMPARE(sent.last().first().toByteArray(), QByteArray::fromHex("AA01"));
    off.content = QStringLiteral("AA 02"); commands.update(0, off);
    buttonOf(restored)->click();
    QCOMPARE(sent.last().first().toByteArray(), QByteArray::fromHex("AA02"));
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *mode = dialog->findChild<QComboBox *>(QStringLiteral("buttonTrigger"));
        mode->setCurrentIndex(mode->findData(QStringLiteral("both")));
        dialog->findChild<QComboBox *>(QStringLiteral("releaseCommandSource"))->setCurrentIndex(0);
        dialog->findChild<QLineEdit *>(QStringLiteral("releaseCommand"))->setText(QStringLiteral("OFF"));
        if (!qEnvironmentVariableIsEmpty("VELIX_CONTROL_PREVIEW")) dialog->grab().save(QStringLiteral("/tmp/velix-button-triggers.png"));
        dialog->accept();
    });
    tile.openSettings();
    QCOMPARE(tile.toJson().value("settings").toObject().value("trigger").toString(), QStringLiteral("both"));
    QCOMPARE(tile.toJson().value("settings").toObject().value("releaseCommand").toString(), QStringLiteral("OFF"));
}

void TestButtonTile::semanticTonePersistsAndAppliesProperty()
{
    ButtonTile tile(QStringLiteral("t"));
    QCOMPARE(buttonOf(tile)->property("tone").toString(), QString());

    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"label", "急停"}, {"tone", "danger"}}}});
    QCOMPARE(buttonOf(tile)->property("tone").toString(), QStringLiteral("danger"));

    ButtonTile copy(QStringLiteral("copy"));
    copy.loadJson(tile.toJson());
    QCOMPARE(copy.toJson().value("settings").toObject().value("tone").toString(), QStringLiteral("danger"));
    QCOMPARE(buttonOf(copy)->property("tone").toString(), QStringLiteral("danger"));

    copy.loadJson(QJsonObject{{"settings", QJsonObject{{"tone", "invalid"}}}});
    QVERIFY(!buttonOf(copy)->property("tone").isValid());
}

// AI 代替用户按按钮：发跟点一下一样的命令；没设置命令时报错，不弹设置窗口
void TestButtonTile::operatePressesWithoutDialogs()
{
    CommandStore commands;
    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "STOP"}, {"lineEnding", "\n"}}}});
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QString error;
    QVERIFY2(tile.operate(QJsonValue(), &error), qPrintable(error));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("STOP\n"));

    ButtonTile empty(QStringLiteral("e"), &commands);
    QVERIFY(!empty.operate(QJsonValue(), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!empty.findChild<QDialog *>());
}

QTEST_MAIN(TestButtonTile)
#include "tst_buttontile.moc"

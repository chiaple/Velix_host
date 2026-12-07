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
#include "data/channelstore.h"
#include "ui/switchtile.h"
#include "ui/switchview.h"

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
    void clickWhileFlowRunsStops();
    void switchSidesRunAndStopFlows();
    void switchOldLayoutKeepsCommands();
    void switchBindsToTriggerRule();
    void customColorPersistsAndStyles();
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


static Automation::AutomationStore *makeFlows(QObject *parent)
{
    auto *automation = new Automation::AutomationStore(parent);
    QStringList errors;
    const QJsonObject log{{"type", "log"}, {"message", "x"}};
    const QJsonObject config{{"flows", QJsonArray{
        QJsonObject{{"id", "sine"}, {"name", "正弦"}, {"steps", QJsonArray{log}}},
        QJsonObject{{"id", "slow_stop"}, {"name", "减速停机"}, {"steps", QJsonArray{log}}}}}};
    if (!automation->load(config, nullptr, &errors)) qWarning() << errors;
    return automation;
}

// 绑定的流程正在运行：默认(新按钮)再点一下请求停止；设成 ignore 不响应；老布局没有这一项保持不响应
void TestButtonTile::clickWhileFlowRunsStops()
{
    QObject owner;
    Automation::AutomationStore *automation = makeFlows(&owner);
    CommandStore commands;
    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.setAutomationStore(automation);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"flowId", "sine"}, {"whileRunning", "stop"}}}});
    QSignalSpy start(&tile, &ButtonTile::flowRequested);
    QSignalSpy stop(&tile, &ButtonTile::flowStopRequested);
    buttonOf(tile)->click();
    QCOMPARE(start.size(), 1);
    tile.setRunningFlowId(QStringLiteral("sine"));
    QVERIFY(buttonOf(tile)->property("flowRunning").toBool());
    QWidget *ring = buttonOf(tile)->findChild<QWidget *>();  // 沿边框流动的光带
    QVERIFY(ring && !ring->isHidden());
    buttonOf(tile)->click();
    QCOMPARE(start.size(), 1);
    QCOMPARE(stop.size(), 1);
    QCOMPARE(stop.first().first().toString(), QStringLiteral("sine"));
    // 别的流程在跑：不算自己在运行，照常请求运行(主窗口那边会因为已有流程在跑而不启动)
    tile.setRunningFlowId(QStringLiteral("slow_stop"));
    QVERIFY(!buttonOf(tile)->property("flowRunning").toBool());
    QTRY_VERIFY(ring->isHidden());  // 渐变回去后才藏起来
    buttonOf(tile)->click();
    QCOMPARE(start.size(), 2);

    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"flowId", "sine"}}}});
    QCOMPARE(tile.toJson().value("settings").toObject().value("whileRunning").toString(), QStringLiteral("ignore"));
    tile.setRunningFlowId(QStringLiteral("sine"));
    buttonOf(tile)->click();
    QCOMPARE(stop.size(), 1);
    QCOMPARE(start.size(), 2);
    // 新建的按钮默认停止
    ButtonTile fresh(QStringLiteral("f"), &commands);
    QCOMPARE(fresh.toJson().value("settings").toObject().value("whileRunning").toString(), QStringLiteral("stop"));
}

// 开关两边各自的动作：开 = 运行流程，关 = 停止它；状态跟着流程走(流程自己结束了开关回到关)
void TestButtonTile::switchSidesRunAndStopFlows()
{
    QObject owner;
    Automation::AutomationStore *automation = makeFlows(&owner);
    ChannelStore store;
    SwitchTile tile(QStringLiteral("s"), &store);
    tile.setAutomationStore(automation);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"onAction", "flow"}, {"onFlowId", "sine"},
                                                       {"offAction", "stopFlow"}, {"offFlowId", "sine"}, {"followFlow", true}}}});
    auto *view = tile.findChild<SwitchView *>();
    QVERIFY(view);
    QSignalSpy start(&tile, &SwitchTile::flowRequested);
    QSignalSpy stop(&tile, &SwitchTile::flowStopRequested);
    QSignalSpy command(&tile, &Tile::commandRequested);
    view->click();
    QCOMPARE(start.size(), 1);
    QCOMPARE(start.first().first().toString(), QStringLiteral("sine"));
    QVERIFY(!view->isOn());  // 跟着流程走：流程真的开始了才变成开
    tile.setRunningFlowId(QStringLiteral("sine"));
    QVERIFY(view->isOn());
    view->click();
    QCOMPARE(stop.size(), 1);
    QCOMPARE(stop.first().first().toString(), QStringLiteral("sine"));
    tile.setRunningFlowId(QString());
    QVERIFY(!view->isOn());
    QVERIFY(command.isEmpty());

    // 混搭：开 = 发命令，关 = 运行减速停机流程；点击即切换
    QString error;
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"onCommand", "MOTOR ON"}, {"offFlowId", "slow_stop"}}}});
    QVERIFY(tile.operate(true, &error));
    QCOMPARE(command.size(), 1);
    QCOMPARE(command.last().first().toByteArray(), QByteArray("MOTOR ON\r\n"));
    QVERIFY(view->isOn());
    QVERIFY(tile.operate(false, &error));
    QCOMPARE(start.last().first().toString(), QStringLiteral("slow_stop"));
    QVERIFY(!view->isOn());

    // 关 = 停止正在运行的任意流程
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"onAction", "none"}, {"offAction", "stopFlow"}}}});
    tile.setRunningFlowId(QStringLiteral("slow_stop"));
    QVERIFY(tile.operate(false, &error));
    QCOMPARE(stop.size(), 2);
    QVERIFY(stop.last().first().toString().isEmpty());
    QVERIFY(!tile.operate(true, &error));
    QVERIFY(!error.isEmpty());
}

// 老布局只有 onCommand / offCommand：照旧发命令，存回去带上动作
void TestButtonTile::switchOldLayoutKeepsCommands()
{
    ChannelStore store;
    SwitchTile tile(QStringLiteral("s"), &store);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"onCommand", "A"}, {"offCommand", "B"}, {"lineEnding", "\n"}}}});
    QSignalSpy command(&tile, &Tile::commandRequested);
    auto *view = tile.findChild<SwitchView *>();
    view->click();
    view->click();
    QCOMPARE(command.size(), 2);
    QCOMPARE(command.at(0).first().toByteArray(), QByteArray("A\n"));
    QCOMPARE(command.at(1).first().toByteArray(), QByteArray("B\n"));
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("onAction").toString(), QStringLiteral("command"));
    QCOMPARE(saved.value("offAction").toString(), QStringLiteral("command"));
}

// 开关绑定触发规则：双向实时同步启用/停用状态，规则不在当前方案时禁用
void TestButtonTile::switchBindsToTriggerRule()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{
        {"flows", QJsonArray{
            QJsonObject{{"id", "BootCheck"}, {"name", "固件更新"},
                        {"steps", QJsonArray{QJsonObject{{"type", "log"}, {"message", "ok"}}}}},
        }},
        {"rules", QJsonArray{
            QJsonObject{
                {"id", "OnBoot"},
                {"name", "设备连接"},
                {"enabled", true},
                {"extract", QJsonObject{{"mode", "whole_line"}}},
                {"condition", QJsonObject{{"op", "contains"}, {"expected", "Inverter Driver"}}},
                {"trigger", QJsonObject{{"mode", "every"}}},
                {"startFlow", "BootCheck"},
            },
        }},
    };
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));

    ChannelStore store;
    SwitchTile tile(QStringLiteral("开关 1"), &store);
    tile.setAutomationStore(&automation);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"text", "设备连接"}, {"ruleId", "OnBoot"}}}});

    auto *view = tile.findChild<SwitchView *>();
    QVERIFY(view);
    QVERIFY(view->isEnabled());
    QVERIFY(view->isOn());  // 初始与规则启用状态同步

    // 点击开关关闭规则
    view->click();
    QVERIFY(!view->isOn());
    QVERIFY(!automation.rules().first().enabled);

    // 侧边栏（外部）重新启用规则：开关自动同步回开
    automation.setRuleEnabled(QStringLiteral("OnBoot"), true);
    QVERIFY(view->isOn());

    // operate() 同样可直接切换规则
    QString error;
    QVERIFY(tile.operate(false, &error));
    QVERIFY(!automation.rules().first().enabled);
    QVERIFY(!view->isOn());
    QVERIFY(tile.operate(true, &error));
    QVERIFY(automation.rules().first().enabled);
    QVERIFY(view->isOn());

    // 保存后保留 ruleId
    QCOMPARE(tile.toJson().value("settings").toObject().value("ruleId").toString(), QStringLiteral("OnBoot"));

    // 切换到没有该规则的方案：开关自动禁用，再切回来重新启用并同步状态
    QVERIFY(automation.load(QJsonObject{{"flows", QJsonArray{}}}, nullptr, &errors));
    QVERIFY(!view->isEnabled());
    QVERIFY(!view->isOn());
    QVERIFY(!tile.operate(true, &error));
    QVERIFY(!error.isEmpty());

    QVERIFY(automation.load(config, nullptr, &errors));
    QVERIFY(view->isEnabled());
    QVERIFY(view->isOn());
}

// 自定义颜色：存回去、按钮带上颜色样式；只给 color 也算自定义；颜色写错退回默认
void TestButtonTile::customColorPersistsAndStyles()
{
    CommandStore commands;
    ButtonTile tile(QStringLiteral("t"), &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "GO"}, {"tone", "custom"}, {"color", "#ff8800"}}}});
    QVERIFY(buttonOf(tile)->styleSheet().contains(QStringLiteral("#ff8800")));
    QVERIFY(!buttonOf(tile)->property("tone").isValid());
    QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("tone").toString(), QStringLiteral("custom"));
    QCOMPARE(saved.value("color").toString(), QStringLiteral("#ff8800"));

    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "GO"}, {"color", "#123456"}}}});
    QCOMPARE(tile.toJson().value("settings").toObject().value("tone").toString(), QStringLiteral("custom"));
    QVERIFY(buttonOf(tile)->styleSheet().contains(QStringLiteral("#123456")));

    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "GO"}, {"tone", "custom"}, {"color", "not a color"}}}});
    QCOMPARE(tile.toJson().value("settings").toObject().value("tone").toString(), QStringLiteral("default"));
    QVERIFY(buttonOf(tile)->styleSheet().isEmpty());

    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "GO"}, {"tone", "danger"}, {"color", "#ff8800"}}}});
    QCOMPARE(buttonOf(tile)->property("tone").toString(), QStringLiteral("danger"));
    QVERIFY(buttonOf(tile)->styleSheet().isEmpty());
}

QTEST_MAIN(TestButtonTile)
#include "tst_buttontile.moc"

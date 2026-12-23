// 旋钮控件：转到哪发哪个值、松手才发、缺口不乱跳、保存再读回；滑条控件改成共用逻辑后照旧
#include <QDoubleSpinBox>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSlider>
#include <QVariantAnimation>
#include <QTest>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QTimer>
#include <QToolButton>
#include "automation/profilestore.h"

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "data/commandstore.h"
#include "ui/controlfeedback.h"
#include "ui/knobtile.h"
#include "ui/slidertile.h"

class TestKnobTile : public QObject
{
    Q_OBJECT
private slots:
    void dragSendsOnRelease();
    void gapDoesNotJump();
    void saveAndLoad();
    void sliderStillWorks();
    void mirrorDoesNotSend();
    void commandFeedback();
    void speedFeedback();
    void modbusFeedback();
    void otherCommandFormats();
    void staticFeedbackSettings();
    void advancedVariableSettings();
    void sliderFillsHexCommand();
    void operateSendsLikeUser();
    void triggerModes();
    void triggerSettingsRoundtrip();
    void operateAnimatesDisplayOnly();
    void boxEditAnimatesSliderOnly();
};

static QJsonObject settings()
{
    return QJsonObject{{"min", 0}, {"max", 100}, {"step", 1}, {"decimals", 0},
                       {"command", "SPEED ${value}"}, {"lineEnding", "\n"}};
}

// 旋钮上角度 degrees(0° 朝右，逆时针为正)方向、离圆心一半半径处的点
static QPoint pointAt(const KnobView *knob, double degrees)
{
    const double radius = std::min(knob->width(), knob->height()) / 4.0;
    const double radians = degrees * 3.14159265358979323846 / 180.0;
    return QPoint(int(std::lround(knob->width() / 2.0 + radius * std::cos(radians))),
                  int(std::lround(knob->height() / 2.0 - radius * std::sin(radians))));
}

void TestKnobTile::dragSendsOnRelease()
{
    KnobTile tile(QStringLiteral("t"), nullptr);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    tile.resize(200, 200);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *knob = tile.findChild<KnobView *>();
    auto *box = tile.findChild<QDoubleSpinBox *>();
    QVERIFY(knob && box);

    QSignalSpy sent(&tile, &Tile::commandRequested);
    // 正上方(90°)是 270° 圆弧的正中间：50
    QTest::mousePress(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, 90));
    QVERIFY(std::abs(box->value() - 50.0) <= 2.0);
    // 转到右边(0°)：从 225° 顺时针转了 225°，225 / 270 × 100 = 83
    QTest::mouseMove(knob, pointAt(knob, 0));
    QVERIFY(std::abs(box->value() - 83.0) <= 2.0);  // 鼠标位置取整到像素，差一两档
    const int value = int(box->value());
    QTest::qWait(250);
    QCOMPARE(sent.size(), 0);  // 默认拖动时不发
    QTest::mouseRelease(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, 0));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("SPEED ") + QByteArray::number(value) + "\n");
}

void TestKnobTile::gapDoesNotJump()
{
    KnobTile tile(QStringLiteral("t"), nullptr);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    tile.resize(200, 200);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *knob = tile.findChild<KnobView *>();
    auto *box = tile.findChild<QDoubleSpinBox *>();

    // 从最大那头(右下，-45°)附近往下拖进缺口、再拖到最小那头(左下)：停在最大，不跳到最小
    QTest::mousePress(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, -40));
    QVERIFY(box->value() > 95.0);
    QTest::mouseMove(knob, pointAt(knob, -80));
    QCOMPARE(box->value(), 100.0);
    QTest::mouseMove(knob, pointAt(knob, -130));
    QCOMPARE(box->value(), 100.0);
    QTest::mouseMove(knob, pointAt(knob, 215));
    QCOMPARE(box->value(), 100.0);
    QTest::mouseRelease(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, 215));
    // 在中间时点缺口：不动
    QTest::mouseClick(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, 90));
    const double middle = box->value();
    QVERIFY(std::abs(middle - 50.0) <= 2.0);
    QTest::mouseClick(knob, Qt::LeftButton, Qt::NoModifier, pointAt(knob, -90));
    QCOMPARE(box->value(), middle);
}

void TestKnobTile::saveAndLoad()
{
    KnobTile tile(QStringLiteral("t"), nullptr);
    QCOMPARE(tile.typeName(), QStringLiteral("knob"));
    tile.loadJson(QJsonObject{{"settings", settings()}});
    tile.findChild<QDoubleSpinBox *>()->setValue(37);
    const QJsonObject saved = tile.toJson();
    QCOMPARE(saved.value("type").toString(), QStringLiteral("knob"));

    KnobTile other(QStringLiteral("o"), nullptr);
    QSignalSpy sent(&other, &Tile::commandRequested);
    other.loadJson(saved);
    QCOMPARE(other.findChild<QDoubleSpinBox *>()->value(), 37.0);
    QCOMPARE(other.findChild<KnobView *>()->value(), 37);
    QCOMPARE(sent.size(), 0);  // 读布局不发命令
}

void TestKnobTile::modbusFeedback()
{
    ModbusConfig config;
    config.slave = 7;
    config.addressBase = 1;
    Modbus::Point speed;
    speed.name = "转速";
    speed.address = 5403;
    config.points.append(speed);
    CommandStore commands;
    Command cmd;
    cmd.format = Command::Format::Modbus;
    cmd.content = "W06 5404 ${value}";
    const auto id = commands.add(cmd);
    SliderTile slider("speed", &commands);
    slider.loadJson({{"settings", QJsonObject{{"commandId", id}, {"max", 1000}}}});
    auto *box = slider.findChild<QDoubleSpinBox *>();
    QSignalSpy sent(&slider, &Tile::commandRequested);
    slider.syncCommand("W 5404 300\r\n", &config);
    QCOMPARE(box->value(), 300.0);
    slider.syncCommand("W06 @7 45404 400", &config);
    QCOMPARE(box->value(), 400.0);
    slider.syncCommand("W 转速 500", &config);
    QCOMPARE(box->value(), 500.0);
    for (const auto *line : {"W @8 5404 1", "W 5405 2", "W16 5404 3", "W05 5404 1", "W 5404 4,5",
                             "R03 5404 1", "W 5404 2.5", "W 5404 4\nW 5404 3"})
        slider.syncCommand(line, &config);
    QCOMPARE(box->value(), 500.0);
    config.addressBase = 0;
    slider.syncCommand("W 45404 333", &config);
    QCOMPARE(box->value(), 500.0);
    slider.syncCommand("W 0x151C 0x12C", &config);
    QCOMPARE(box->value(), 300.0);
    QCOMPARE(ControlFeedback::commandValue("W06 5404 321", nullptr, {}, "W 5404 ${value}", &config), QString("321"));
    QCOMPARE(ControlFeedback::commandValue("W05 0 1", nullptr, {}, "W 00001 ${value}", &config), QString("1"));
    QVERIFY(ControlFeedback::commandValue("W 5404 300", &commands, id).isEmpty());
    QCOMPARE(sent.count(), 0);
}

void TestKnobTile::speedFeedback()
{
    CommandStore commands;
    Command speed;
    speed.content = "speed ${value}";
    const auto id = commands.add(speed);
    SliderTile slider("speed", &commands);
    slider.loadJson({{"settings", QJsonObject{{"commandId", id}, {"max", 1000}}}});
    slider.show();
    auto *box = slider.findChild<QDoubleSpinBox *>();
    auto *track = slider.findChild<QSlider *>();
    QVERIFY(box && track);
    QSignalSpy sent(&slider, &Tile::commandRequested);
    slider.syncCommand("speed 300\r\n");
    QTRY_COMPARE(box->value(), 300.0);
    QCOMPARE(track->value(), 300);
    QCOMPARE(sent.count(), 0);
}

void TestKnobTile::commandFeedback()
{
    Automation::AutomationStore automation;
    QStringList errors;
    QVERIFY(automation.load({{"variables", QJsonObject{{"speed", QJsonObject{{"static", true}, {"value", "0"}}}}}},
                            nullptr, &errors));
    CommandStore commands;
    Command command;
    command.content = "SET_SPEED ${value}";
    const auto id = commands.add(command);
    SliderTile slider("速度", &commands);
    slider.setAutomationStore(&automation);
    slider.loadJson({{"settings", QJsonObject{{"variable", "speed"}, {"commandId", id}, {"max", 1000}}}});
    KnobTile knob("转速", nullptr);
    knob.loadJson({{"settings", QJsonObject{{"command", "SET_SPEED ${value}"}, {"max", 1000}}}});
    QSignalSpy sliderSent(&slider, &Tile::commandRequested);
    QSignalSpy knobSent(&knob, &Tile::commandRequested);
    auto *box = slider.findChild<QDoubleSpinBox *>();
    box->setValue(50); // 用户刚输入的旧值还在等待定时发送
    slider.syncCommand("SET_SPEED  300\r\n");
    knob.syncCommand("SET_SPEED 300\n");
    QCOMPARE(box->value(), 300.0);
    QCOMPARE(knob.findChild<QDoubleSpinBox *>()->value(), 300.0);
    QCOMPARE(automation.variables().value("speed"), QString("300"));
    for (const auto *invalid : {"RESET_SPEED 400", "SET_SPEED 300 400", "SET_SPEED 2\nSTOP", "SET_SPEED nan",
                                "SET_SPEED inf", "SET_SPEED 400rpm", "SET_SPEED", "SET_SPEED 4e999"})
        slider.syncCommand(invalid);
    QCOMPARE(box->value(), 300.0);
    slider.syncValue("280");
    QCOMPARE(box->value(), 280.0);
    QCOMPARE(automation.variables().value("speed"), QString("280"));
    command.content = "SET,${value},END";
    commands.update(0, command);
    slider.syncCommand("SET_SPEED 400");
    QCOMPARE(box->value(), 280.0);
    slider.syncCommand("SET,2.5e2,END");
    QCOMPARE(box->value(), 250.0);
    command.format = Command::Format::Hex;
    commands.update(0, command);
    slider.syncCommand("SET,200,END");
    QCOMPARE(box->value(), 250.0);
    commands.remove(0);
    slider.syncCommand("SET,300,END");
    QCOMPARE(box->value(), 250.0);
    QTest::qWait(160);
    QCOMPARE(sliderSent.count(), 0);
    QCOMPARE(knobSent.count(), 0);
}

void TestKnobTile::otherCommandFormats()
{
    QByteArray pending;
    QVERIFY(ControlFeedback::terminalLines(pending, "SET_PO").isEmpty());
    const auto lines = ControlFeedback::terminalLines(pending, "S  1.59\b\r\nSET_CUR 2\n");
    QCOMPARE(lines.size(), 2);
    QCOMPARE(ControlFeedback::commandValue(lines[0], nullptr, {}, "SET_POS ${value}"), QString("1.5"));
    QCOMPARE(ControlFeedback::commandValue(lines[1], nullptr, {}, "SET_CUR ${value}"), QString("2"));
    QVERIFY(ControlFeedback::commandValue(lines[0], nullptr, {}, "SET_CUR ${value}").isEmpty());
    QVERIFY(ControlFeedback::terminalLines(pending, "\x1b[A123\r").isEmpty());
    CommandStore commands;
    Command cmd;
    cmd.format = Command::Format::Hex;
    cmd.content = "AA 55 07 ${value:i16le*10}";
    cmd.checksum = Checksum::Type::Xor8;
    const auto id = commands.add(cmd);
    QVERIFY(cmd.fill("value", -12.5, "-12.5"));
    auto data = cmd.payload();
    QCOMPARE(ControlFeedback::commandValue(data, &commands, id), QString("-12.5"));
    data[data.size() - 1] ^= 1;
    QVERIFY(ControlFeedback::commandValue(data, &commands, id).isEmpty());
    cmd.format = Command::Format::Modbus;
    cmd.content = "W06 40101 ${value}";
    commands.update(0, cmd);
    QCOMPARE(ControlFeedback::commandValue("W06 40101 37\n", &commands, id), QString("37"));
    QVERIFY(ControlFeedback::commandValue("W06 40102 37\n", &commands, id).isEmpty());
}

void TestKnobTile::advancedVariableSettings()
{
    Automation::AutomationStore automation;
    Automation::ProfileStore profiles(&automation, nullptr, nullptr);
    struct EditableSlider : SliderTile { using SliderTile::SliderTile; using SliderTile::openSettings; } tile("速度", nullptr);
    tile.setAutomationStore(&automation, &profiles);
    auto config = settings();
    config.insert("variable", "speed");
    tile.loadJson({{"settings", config}});
    QStringList errors;
    QVERIFY(automation.load({{"variables", QJsonObject{{"speed", QJsonObject{{"static", true}, {"value", "0"}}}}}},
                            nullptr, &errors));
    auto binding = [&] { return tile.toJson().value("settings").toObject().value("variable").toString(); };
    auto checkDialog = [&](bool bound) {
        bool passed = false;
        QTimer::singleShot(0, &tile, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *toggle = dialog->findChild<QToolButton *>("advancedSettings");
            auto *variable = dialog->findChild<QComboBox *>("sharedVariable");
            if (toggle && variable && toggle->isChecked() == bound && variable->isVisible() == bound
                && variable->currentData().toString() == binding()) {
                toggle->click();
                passed = variable->isVisible() != bound;
            }
            dialog->accept();
        });
        tile.openSettings();
        QVERIFY(passed);
    };
    checkDialog(true);
    QCOMPARE(binding(), QString("speed"));
    QCOMPARE(profiles.create("other", nullptr), 1);
    QVERIFY(profiles.switchTo(1).isEmpty());
    checkDialog(true);
    QCOMPARE(binding(), QString("speed"));
    QVERIFY(profiles.switchTo(0).isEmpty());
    QVERIFY(automation.load({}, nullptr, &errors));
    QVERIFY(binding().isEmpty());
    checkDialog(false);
}

void TestKnobTile::staticFeedbackSettings()
{
    ChannelStore channels(10);
    channels.setStaticValues({{"目标转速", "rpm"}}, {42});
    channels.setAlias(0, "别名");
    struct EditableSlider : SliderTile { using SliderTile::SliderTile; using SliderTile::openSettings; } tile("速度", nullptr);
    tile.setFeedbackStore(&channels);
    tile.loadJson({{"settings", settings()}});
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto *feedback = dialog->findChild<QComboBox *>("feedbackChannel");
        if (feedback)
            feedback->setCurrentIndex(feedback->findText("目标转速"));
        dialog->accept();
    });
    tile.openSettings();
    QCOMPARE(tile.feedbackChannel(), QString("目标转速"));
    QCOMPARE(tile.findChild<QDoubleSpinBox *>()->value(), 42.0);
    KnobTile restored("旋钮", nullptr);
    restored.loadJson(tile.toJson());
    QCOMPARE(restored.feedbackChannel(), QString("目标转速"));
    QCOMPARE(sent.count(), 0);
}

void TestKnobTile::mirrorDoesNotSend()
{
    SliderTile tile("slider", nullptr);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QSignalSpy edited(&tile, &SliderTile::userValueEdited);
    auto *slider = tile.findChild<QSlider *>();
    QVERIFY(tile.syncDisplayValue(47));
    QCOMPARE(slider->value(), 47);
    QCOMPARE(edited.size(), 0);
    QVERIFY(!tile.syncDisplayValue(101));
    slider->setSliderDown(true);
    slider->setValue(74);
    QVERIFY(!tile.syncDisplayValue(12));
    QCOMPARE(edited.size(), 1);
    QCOMPARE(sent.size(), 0);
    slider->setSliderDown(false);
    QCOMPARE(sent.size(), 1);
    QVERIFY(tile.syncDisplayValue(49));
    QTest::qWait(150);
    QCOMPARE(edited.size(), 1);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(tile.toJson().value("settings").toObject().value("value").toInt(), 49);
}

void TestKnobTile::sliderStillWorks()
{
    SliderTile tile(QStringLiteral("t"), nullptr);
    QCOMPARE(tile.typeName(), QStringLiteral("slider"));
    tile.loadJson(QJsonObject{{"settings", settings()}});
    auto *slider = tile.findChild<QSlider *>();
    QVERIFY(slider);
    QCOMPARE(slider->orientation(), Qt::Horizontal);
    QSignalSpy sent(&tile, &Tile::commandRequested);
    slider->setValue(20);  // 键盘 / 滚轮改的值：攒 100 ms 发一条
    QTRY_COMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("SPEED 20\n"));
}

// 绑定十六进制指令：${value:i16le} 按类型编成字节；没写占位符的十六进制指令原样发
void TestKnobTile::sliderFillsHexCommand()
{
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("转速");
    command.format = Command::Format::Hex;
    command.content = QStringLiteral("AA 55 ${value:i16le}");
    command.checksum = Checksum::Type::Xor8;
    const QString id = commands.add(command);
    SliderTile tile(QStringLiteral("t"), &commands);
    QJsonObject json = settings();
    json.insert("commandId", id);
    json.insert("min", -100);
    tile.loadJson(QJsonObject{{"settings", json}});
    auto *box = tile.findChild<QDoubleSpinBox *>();  // 滑条按格子数走，负数值从数值框填
    QVERIFY(box);
    QSignalSpy sent(&tile, &Tile::commandRequested);
    box->setValue(-2);
    QTRY_COMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray().toHex(' '), QByteArray("aa 55 fe ff fe"));  // XOR8 = AA^55^FE^FF = FE

    command.content = QStringLiteral("AA 55 01");
    commands.update(0, command);
    box->setValue(3);
    QTRY_COMPARE(sent.size(), 2);
    QCOMPARE(sent.at(1).at(0).toByteArray().toHex(' '), QByteArray("aa 55 01 fe"));
}

// AI 代替用户操作：设成那个值、马上按绑定的指令发(跟手动发的字节一样)；超出范围、不是数值时不发
void TestKnobTile::operateSendsLikeUser()
{
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("转速");
    command.format = Command::Format::Hex;
    command.content = QStringLiteral("AA 55 ${value:i16le}");
    command.checksum = Checksum::Type::Xor8;
    const QString id = commands.add(command);
    SliderTile tile(QStringLiteral("SET_SPEED"), &commands);
    QJsonObject json = settings();
    json.insert("commandId", id);
    json.insert("max", 3000);
    tile.loadJson(QJsonObject{{"settings", json}});
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QString error;
    QVERIFY2(tile.operate(QJsonValue(900), &error), qPrintable(error));
    QCOMPARE(sent.size(), 1);  // 立即发，不等 100 ms
    QCOMPARE(sent.at(0).at(0).toByteArray().toHex(' '), QByteArray("aa 55 84 03 78"));  // 900 = 0x0384，XOR8 = 78
    QCOMPARE(tile.findChild<QDoubleSpinBox *>()->value(), 900.0);
    QVERIFY(tile.operate(QJsonValue(QStringLiteral("12")), &error));  // 模型常把数字写成字符串
    QCOMPARE(sent.size(), 2);
    QVERIFY(!tile.operate(QJsonValue(5000), &error));
    QVERIFY(error.contains(QStringLiteral("范围")));
    QVERIFY(!tile.operate(QJsonValue(QStringLiteral("fast")), &error));
    QCOMPARE(sent.size(), 2);
    QTest::qWait(200);
    QCOMPARE(sent.size(), 2);  // 不会再由定时器补发一次

    SliderTile empty(QStringLiteral("x"), &commands);
    QVERIFY(!empty.operate(QJsonValue(1), &error));
    QVERIFY(!error.isEmpty());
}

void TestKnobTile::triggerModes()
{
    for (const QString &mode : {QStringLiteral("release"), QStringLiteral("change"), QStringLiteral("both"), QStringLiteral("legacy")}) {
        SliderTile tile(QStringLiteral("t"), nullptr);
        auto config = settings();
        config.insert("sendTrigger", mode);
        config.insert("sendWhileDragging", true); // 旧布局流式发送的兼容行为。
        tile.loadJson({{"settings", config}});
        QSignalSpy sent(&tile, &Tile::commandRequested);
        auto *slider = tile.findChild<QSlider *>();
        slider->setSliderDown(true);
        slider->setValue(20);
        if (mode == QLatin1String("release")) { QTest::qWait(150); QCOMPARE(sent.size(), 0); }
        else { QTRY_COMPARE(sent.size(), 1); }
        slider->setSliderDown(false);
        QCOMPARE(sent.size(), mode == QLatin1String("both") ? 2 : 1);
        QCOMPARE(sent.last().first().toByteArray(), QByteArray("SPEED 20\n"));
        // 尚未到发送周期便松开，最终值仍须送达且不能再发迟到的重复消息。
        sent.clear();
        slider->setSliderDown(true); slider->setValue(30); slider->setSliderDown(false);
        QCOMPARE(sent.size(), 1);
        QTest::qWait(150); QCOMPARE(sent.size(), 1);
        QCOMPARE(sent.first().first().toByteArray(), QByteArray("SPEED 30\n"));
        SliderTile restored(QStringLiteral("copy"), nullptr);
        QSignalSpy loading(&restored, &Tile::commandRequested);
        restored.loadJson(tile.toJson());
        QCOMPARE(loading.size(), 0);
        QCOMPARE(restored.toJson().value("settings").toObject().value("sendTrigger").toString(), mode);
    }
    // 旋钮复用同一套触发方式。
    KnobTile knob(QStringLiteral("k"), nullptr);
    auto config = settings(); config.insert("sendTrigger", "both"); knob.loadJson({{"settings", config}});
    auto *view = knob.findChild<KnobView *>();
    QSignalSpy sent(&knob, &Tile::commandRequested);
    view->setSliderDown(true); view->setValue(50); QTRY_COMPARE(sent.size(), 1);
    view->setSliderDown(false); QCOMPARE(sent.size(), 2);
}

void TestKnobTile::triggerSettingsRoundtrip()
{
    struct EditableSlider : SliderTile { using SliderTile::SliderTile; using SliderTile::openSettings; } tile(QStringLiteral("t"), nullptr);
    tile.loadJson({{"settings", settings()}});
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *mode = dialog->findChild<QComboBox *>(QStringLiteral("sendTrigger"));
        mode->setCurrentIndex(mode->findData(QStringLiteral("both")));
        if (!qEnvironmentVariableIsEmpty("VELIX_CONTROL_PREVIEW")) dialog->grab().save(QStringLiteral("/tmp/velix-slider-triggers.png"));
        dialog->accept();
    });
    tile.openSettings();
    QCOMPARE(tile.toJson().value("settings").toObject().value("sendTrigger").toString(), QStringLiteral("both"));
}

// 显示着的滑条被外部改值：命令马上按新值发，滑条和数值框平滑滑过去；途中按住滑条就停下
void TestKnobTile::operateAnimatesDisplayOnly()
{
    SliderTile tile(QStringLiteral("t"), nullptr);
    QJsonObject json = settings();
    json.insert("max", 1000);
    tile.loadJson(QJsonObject{{"settings", json}});
    tile.resize(300, 80);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *box = tile.findChild<QDoubleSpinBox *>();
    auto *slider = tile.findChild<QSlider *>();
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QString error;
    QVERIFY(tile.operate(QJsonValue(900), &error));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("SPEED 900\n"));
    QVERIFY(box->value() < 900.0);  // 还在滑
    QTest::qWait(60);
    QVERIFY(box->value() > 0.0 && box->value() < 900.0);
    QTRY_COMPARE(box->value(), 900.0);
    QCOMPARE(slider->value(), 900);
    QCOMPARE(sent.size(), 1);  // 动画不发命令

    // 途中按住滑条：停在当前值
    QVERIFY(tile.operate(QJsonValue(100), &error));
    QTest::qWait(30);
    emit slider->sliderPressed();
    QCOMPARE(box->value(), 100.0);
    QTest::qWait(350);
    QCOMPARE(box->value(), 100.0);
}

void TestKnobTile::boxEditAnimatesSliderOnly()
{
    SliderTile tile(QStringLiteral("t"), nullptr);
    QJsonObject json = settings();
    json.insert("max", 1000);
    tile.loadJson(QJsonObject{{"settings", json}});
    tile.resize(300, 80);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *box = tile.findChild<QDoubleSpinBox *>();
    auto *slider = tile.findChild<QSlider *>();
    QVERIFY(box && slider);
    QSignalSpy sent(&tile, &Tile::commandRequested);

    box->setValue(900);
    QCOMPARE(box->value(), 900.0);
    QVERIFY(slider->value() < 900);
    // 显式推进动画，避免 CI 窗口刷新延迟让固定等待错过中间帧。
    auto *animation = tile.findChild<QVariantAnimation *>("sliderValueAnimation");
    QVERIFY(animation);
    QCOMPARE(animation->state(), QAbstractAnimation::Running);
    animation->setCurrentTime(animation->duration() / 2);
    QCOMPARE(box->value(), 900.0);
    QVERIFY(slider->value() > 0 && slider->value() < 900);
    QTRY_COMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("SPEED 900\n"));
    QTRY_COMPARE(slider->value(), 900);
    QCOMPARE(sent.size(), 1);

    // 动画途中再次改输入框：输入框保持最新值，滑条从当前位置平滑滑过去
    box->setValue(200);
    QCOMPARE(box->value(), 200.0);
    QCOMPARE(animation->state(), QAbstractAnimation::Running);
    animation->setCurrentTime(animation->duration() / 2);
    QCOMPARE(box->value(), 200.0);
    QVERIFY(slider->value() > 200 && slider->value() < 900);
    QTRY_COMPARE(slider->value(), 200);
    QTRY_COMPARE(sent.size(), 2);
    QCOMPARE(sent.at(1).at(0).toByteArray(), QByteArray("SPEED 200\n"));
}

QTEST_MAIN(TestKnobTile)
#include "tst_knobtile.moc"

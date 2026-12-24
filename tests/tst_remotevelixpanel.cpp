#include <QtTest>

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

#include "ai/mcpbridge.h"
#include "comm/remotevelixsource.h"
#include "comm/remoteaccess.h"
#include "ui/connection/remotevelixpanel.h"

class RemoteVelixPanelTest : public QObject
{
    Q_OBJECT

private slots:
#ifdef VELIX_HAS_WEBSOCKETS
    void relayForm();
#endif
    void controlsRemoteDeviceConnectionAndProtocol();
    void readOnlyRemoteDisablesEditingButShowsStatus();
    void configuresRemoteModbusAndOtherModes();
};

#ifdef VELIX_HAS_WEBSOCKETS
void RemoteVelixPanelTest::relayForm()
{
    RemoteVelixPanel panel;
    auto *address = panel.findChild<QLineEdit *>("remoteAddress");
    auto *key = panel.findChild<QLineEdit *>("remoteSecret");
    QVERIFY(address && key);
    QVERIFY(!panel.findChild<QComboBox *>("remoteRoute"));
    QVERIFY(!panel.findChild<QLineEdit *>("remoteDeviceId"));
    QCOMPARE(key->echoMode(), QLineEdit::Password);
    panel.setEndpoint("localhost:27410", "direct-token", 140);
    address->selectAll();
    address->insert("relay.example.com");
    QVERIFY(key->text().isEmpty());
    key->setText("private-key");
    const auto saved = panel.saveSettings();
    QCOMPARE(saved.value("url").toString(), "relay.example.com");
    QCOMPARE(saved.value("intervalMs").toInt(), 140);
    QVERIFY(!QJsonDocument(saved).toJson().contains("private-key"));
    const QString link = "https://relay.example.com/d/0123456789abcdef01234567";
    address->selectAll();
    address->insert(link);
    QCOMPARE(panel.saveSettings().value("url").toString(), link);
    QString error;
    QVERIFY(!panel.open(&error));
    QVERIFY(!error.isEmpty());
    panel.loadSettings(saved);
    QCOMPARE(address->text(), "relay.example.com");
    panel.setConnected(true);
    QVERIFY(!address->isEnabled() && !key->isEnabled());
    panel.setConnected(false);
    panel.loadSettings({{"url","127.0.0.1:27410"}});
    QCOMPARE(address->text(), "127.0.0.1:27410");
}
#endif

void RemoteVelixPanelTest::controlsRemoteDeviceConnectionAndProtocol()
{
    struct FakeDesktopA
    {
        QString status = QStringLiteral("disconnected");
        QString kind = QStringLiteral("serial");
        QString protocol = QStringLiteral("auto");
        QString description;
        QString brief = QStringLiteral("/dev/cu.usbA · 115200");
        int session = 1;
        QJsonObject panelSettings{
            {QStringLiteral("serial"), QJsonObject{
                {QStringLiteral("port"), QStringLiteral("/dev/cu.usbA")},
                {QStringLiteral("baud"), QStringLiteral("115200")},
                {QStringLiteral("options"), QJsonObject{
                    {QStringLiteral("dataBits"), 8},
                    {QStringLiteral("parity"), QStringLiteral("N")},
                    {QStringLiteral("stopBits"), 1},
                    {QStringLiteral("flowControl"), QStringLiteral("none")},
                }},
            }},
            {QStringLiteral("tcpClient"), QJsonObject{
                {QStringLiteral("host"), QStringLiteral("127.0.0.1")},
                {QStringLiteral("port"), 8080},
            }},
        };
        QString lastAction;
        QString lastKind;
        QJsonObject lastSettings;
        QString lastProtocol;
    } desktopA;

    Ai::McpBridgeServer server;
    server.setHostProvider([&desktopA]() {
        Ai::ToolHost host;
        host.readAppState = [&desktopA]() {
            return QJsonObject{
                {QStringLiteral("connection"), QJsonObject{
                    {QStringLiteral("status"), desktopA.status},
                    {QStringLiteral("currentKind"), desktopA.kind},
                    {QStringLiteral("description"), desktopA.description},
                    {QStringLiteral("brief"), desktopA.brief},
                    {QStringLiteral("session"), QString::number(desktopA.session)},
                    {QStringLiteral("serialPorts"), QJsonArray{
                        QJsonObject{{QStringLiteral("label"), QStringLiteral("/dev/cu.usbA (CH340)")},
                                    {QStringLiteral("port"), QStringLiteral("/dev/cu.usbA")}},
                        QJsonObject{{QStringLiteral("label"), QStringLiteral("/dev/cu.usbB (FTDI)")},
                                    {QStringLiteral("port"), QStringLiteral("/dev/cu.usbB")}},
                    }},
                    {QStringLiteral("availableKinds"), QJsonArray{
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("serial")}, {QStringLiteral("title"), QStringLiteral("串口")}},
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("tcpClient")}, {QStringLiteral("title"), QStringLiteral("TCP 客户端")}},
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("remoteVelix")}, {QStringLiteral("title"), QStringLiteral("远程 Velix")}},
                    }},
                    {QStringLiteral("panelSettings"), desktopA.panelSettings},
                }},
                {QStringLiteral("protocol"), QJsonObject{
                    {QStringLiteral("current"), desktopA.protocol},
                    {QStringLiteral("available"), QJsonArray{
                        QJsonObject{{QStringLiteral("key"), QStringLiteral("auto")}, {QStringLiteral("label"), QStringLiteral("自动识别")}},
                        QJsonObject{{QStringLiteral("key"), QStringLiteral("justfloat")}, {QStringLiteral("label"), QStringLiteral("仅 JustFloat")}},
                    }},
                }},
            };
        };
        host.controlConnection = [&desktopA](const QString &action, const QString &kind,
                                             const QJsonObject &settings, const QString &protocol,
                                             QString *error) {
            Q_UNUSED(error);
            desktopA.lastAction = action;
            desktopA.lastKind = kind;
            desktopA.lastSettings = settings;
            desktopA.lastProtocol = protocol;
            if (action == QLatin1String("connect")) {
                if (!kind.isEmpty())
                    desktopA.kind = kind;
                if (!settings.isEmpty()) {
                    QJsonObject cur = desktopA.panelSettings.value(desktopA.kind).toObject();
                    for (auto it = settings.constBegin(); it != settings.constEnd(); ++it)
                        cur.insert(it.key(), it.value());
                    desktopA.panelSettings.insert(desktopA.kind, cur);
                }
                if (!protocol.isEmpty())
                    desktopA.protocol = protocol;
                desktopA.status = QStringLiteral("connected");
                ++desktopA.session;
                if (desktopA.kind == QLatin1String("serial")) {
                    const QJsonObject s = desktopA.panelSettings.value(QStringLiteral("serial")).toObject();
                    desktopA.description = QStringLiteral("%1 · %2").arg(s.value(QStringLiteral("port")).toString(),
                                                                         s.value(QStringLiteral("baud")).toString());
                } else {
                    const QJsonObject t = desktopA.panelSettings.value(QStringLiteral("tcpClient")).toObject();
                    desktopA.description = QStringLiteral("%1:%2").arg(t.value(QStringLiteral("host")).toString())
                                               .arg(t.value(QStringLiteral("port")).toInt());
                }
                return true;
            }
            if (action == QLatin1String("disconnect")) {
                desktopA.status = QStringLiteral("disconnected");
                desktopA.description.clear();
                ++desktopA.session;
                return true;
            }
            if (action == QLatin1String("set_protocol")) {
                desktopA.protocol = protocol;
                return true;
            }
            return true;
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = true;
    cfg.accessKey = RemoteAccess::generate();
    cfg.requireLocalKey = true;
    QVERIFY(server.setConfig(cfg));
    QVERIFY(server.isListening());

    RemoteVelixPanel panel;
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *section = panel.findChild<QWidget *>(QStringLiteral("remoteDeviceSection"));
    auto *kindBox = panel.findChild<QComboBox *>(QStringLiteral("remoteDeviceKind"));
    auto *protoBox = panel.findChild<QComboBox *>(QStringLiteral("remoteDeviceProtocol"));
    auto *portBox = panel.findChild<QComboBox *>(QStringLiteral("remoteSerialPort"));
    auto *baudBox = panel.findChild<QComboBox *>(QStringLiteral("remoteSerialBaud"));
    auto *tcpHost = panel.findChild<QLineEdit *>(QStringLiteral("remoteTcpHost"));
    auto *tcpPort = panel.findChild<QSpinBox *>(QStringLiteral("remoteTcpPort"));
    auto *connectBtn = panel.findChild<QPushButton *>(QStringLiteral("popoverConnect"));
    QVERIFY(section && kindBox && protoBox && portBox && baudBox && tcpHost && tcpPort && connectBtn);
    QVERIFY(!section->isVisible());

    panel.setEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(server.listeningPort()),
                      cfg.accessKey, 50);
    QString err;
    QVERIFY(panel.open(&err));

    QTRY_VERIFY_WITH_TIMEOUT(section->isVisible(), 3000);
    // remoteVelix 被排除，只列出 serial 和 tcpClient
    QCOMPARE(kindBox->count(), 2);
    QCOMPARE(kindBox->currentData().toString(), QStringLiteral("serial"));
    QCOMPARE(portBox->count(), 2);
    QCOMPARE(portBox->itemData(1).toString(), QStringLiteral("/dev/cu.usbB"));

    // 1. 选远端第二个串口 + 921600 波特率并连接远端设备
    portBox->setCurrentIndex(1);
    baudBox->setCurrentText(QStringLiteral("921600"));
    connectBtn->click();

    QTRY_COMPARE_WITH_TIMEOUT(desktopA.status, QStringLiteral("connected"), 3000);
    QCOMPARE(desktopA.lastAction, QStringLiteral("connect"));
    QCOMPARE(desktopA.lastKind, QStringLiteral("serial"));
    QCOMPARE(desktopA.lastSettings.value(QStringLiteral("port")).toString(), QStringLiteral("/dev/cu.usbB"));
    QCOMPARE(desktopA.lastSettings.value(QStringLiteral("baud")).toString(), QStringLiteral("921600"));
    QTRY_COMPARE_WITH_TIMEOUT(connectBtn->property("state").toString(), QStringLiteral("connected"), 3000);
    QVERIFY(!kindBox->isEnabled());
    QVERIFY(!portBox->isEnabled());

    // 2. 切换远端解码协议
    const int jfIdx = protoBox->findData(QStringLiteral("justfloat"));
    QVERIFY(jfIdx >= 0);
    protoBox->setCurrentIndex(jfIdx);
    emit protoBox->activated(jfIdx);
    QTRY_COMPARE_WITH_TIMEOUT(desktopA.protocol, QStringLiteral("justfloat"), 3000);

    // 3. 断开远端设备
    QTRY_VERIFY_WITH_TIMEOUT(connectBtn->isEnabled(), 3000);
    connectBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(desktopA.status, QStringLiteral("disconnected"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(connectBtn->property("state").toString(), QStringLiteral("idle"), 3000);
    QVERIFY(kindBox->isEnabled());

    // 4. 切换远端到 TCP 客户端并改主机/端口后连接
    const int tcpIdx = kindBox->findData(QStringLiteral("tcpClient"));
    QVERIFY(tcpIdx >= 0);
    kindBox->setCurrentIndex(tcpIdx);
    emit kindBox->activated(tcpIdx);
    tcpHost->setText(QStringLiteral("10.1.2.3"));
    emit tcpHost->textEdited(QStringLiteral("10.1.2.3"));
    tcpPort->setValue(9090);
    QTRY_VERIFY_WITH_TIMEOUT(connectBtn->isEnabled(), 3000);
    connectBtn->click();

    QTRY_COMPARE_WITH_TIMEOUT(desktopA.status, QStringLiteral("connected"), 3000);
    QCOMPARE(desktopA.kind, QStringLiteral("tcpClient"));
    QCOMPARE(desktopA.lastSettings.value(QStringLiteral("host")).toString(), QStringLiteral("10.1.2.3"));
    QCOMPARE(desktopA.lastSettings.value(QStringLiteral("port")).toInt(), 9090);

    // 5. 断开与远端 Velix 的会话后隐藏远端设备控制区，且 summaryChanged -> setConnected(false) 不会递归
    int summaryHits = 0;
    connect(&panel, &ConnectionPanel::summaryChanged, &panel, [&] {
        ++summaryHits;
        QVERIFY(summaryHits <= 4);
        panel.setConnected(false);
    });
    panel.remoteSource()->close();
    panel.setConnected(false);
    QVERIFY(!section->isVisible());
    QVERIFY(summaryHits <= 1);
}

void RemoteVelixPanelTest::readOnlyRemoteDisablesEditingButShowsStatus()
{
    Ai::McpBridgeServer server;
    server.setHostProvider([]() {
        Ai::ToolHost host;
        host.readAppState = []() {
            return QJsonObject{
                {QStringLiteral("connection"), QJsonObject{
                    {QStringLiteral("status"), QStringLiteral("connected")},
                    {QStringLiteral("currentKind"), QStringLiteral("serial")},
                    {QStringLiteral("description"), QStringLiteral("COM5 · 2000000")},
                    {QStringLiteral("session"), QStringLiteral("2")},
                    {QStringLiteral("availableKinds"), QJsonArray{
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("serial")}, {QStringLiteral("title"), QStringLiteral("串口")}},
                    }},
                }},
            };
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = false;
    QVERIFY(server.setConfig(cfg));

    RemoteVelixPanel panel;
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    panel.setEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(server.listeningPort()), {}, 50);
    QString err;
    QVERIFY(panel.open(&err));

    auto *section = panel.findChild<QWidget *>(QStringLiteral("remoteDeviceSection"));
    auto *statusLabel = panel.findChild<QLabel *>(QStringLiteral("remoteDeviceStatus"));
    auto *connectBtn = panel.findChild<QPushButton *>(QStringLiteral("popoverConnect"));
    auto *kindBox = panel.findChild<QComboBox *>(QStringLiteral("remoteDeviceKind"));
    QVERIFY(section && statusLabel && connectBtn && kindBox);

    QTRY_VERIFY_WITH_TIMEOUT(section->isVisible(), 3000);
    QVERIFY(statusLabel->text().contains(QStringLiteral("COM5")));
    QVERIFY(statusLabel->text().contains(QStringLiteral("只读")));
    QVERIFY(!connectBtn->isEnabled());
    QVERIFY(!kindBox->isEnabled());

    panel.remoteSource()->close();
}

void RemoteVelixPanelTest::configuresRemoteModbusAndOtherModes()
{
    struct FakeHost
    {
        QString status = QStringLiteral("disconnected");
        QString kind = QStringLiteral("modbus");
        int session = 1;
        QJsonObject panelSettings{
            {QStringLiteral("modbus"), QJsonObject{
                {QStringLiteral("mode"), QStringLiteral("rtu")},
                {QStringLiteral("port"), QStringLiteral("/dev/cu.usbA")},
                {QStringLiteral("baudRate"), 115200},
                {QStringLiteral("serial"), QJsonObject{
                    {QStringLiteral("dataBits"), 8},
                    {QStringLiteral("parity"), QStringLiteral("E")},
                    {QStringLiteral("stopBits"), 1},
                    {QStringLiteral("flowControl"), QStringLiteral("none")},
                }},
                {QStringLiteral("host"), QStringLiteral("127.0.0.1")},
                {QStringLiteral("tcpPort"), 502},
                {QStringLiteral("slave"), 1},
                {QStringLiteral("addressBase"), 0},
                {QStringLiteral("intervalMs"), 100},
                {QStringLiteral("timeoutMs"), 500},
                {QStringLiteral("points"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("P1")}}}},
            }},
            {QStringLiteral("ssh"), QJsonObject{
                {QStringLiteral("host"), QStringLiteral("192.168.1.50")},
                {QStringLiteral("port"), 22},
                {QStringLiteral("user"), QStringLiteral("pi")},
            }},
            {QStringLiteral("rtt"), QJsonObject{
                {QStringLiteral("device"), QStringLiteral("STM32F407VG")},
                {QStringLiteral("interface"), QStringLiteral("swd")},
                {QStringLiteral("speedKHz"), 4000},
            }},
            {QStringLiteral("simulated"), QJsonObject{
                {QStringLiteral("performance"), false},
                {QStringLiteral("performanceRate"), 5000},
                {QStringLiteral("performanceChannels"), 8},
            }},
        };
        QString lastKind;
        QJsonObject lastSettings;
    } fake;

    Ai::McpBridgeServer server;
    server.setHostProvider([&fake]() {
        Ai::ToolHost host;
        host.readAppState = [&fake]() {
            return QJsonObject{
                {QStringLiteral("connection"), QJsonObject{
                    {QStringLiteral("status"), fake.status},
                    {QStringLiteral("currentKind"), fake.kind},
                    {QStringLiteral("session"), QString::number(fake.session)},
                    {QStringLiteral("serialPorts"), QJsonArray{
                        QJsonObject{{QStringLiteral("label"), QStringLiteral("/dev/cu.usbA")},
                                    {QStringLiteral("port"), QStringLiteral("/dev/cu.usbA")}},
                    }},
                    {QStringLiteral("availableKinds"), QJsonArray{
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("modbus")}, {QStringLiteral("title"), QStringLiteral("Modbus")}},
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("ssh")}, {QStringLiteral("title"), QStringLiteral("SSH")}},
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("rtt")}, {QStringLiteral("title"), QStringLiteral("J-Link RTT")}},
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("simulated")}, {QStringLiteral("title"), QStringLiteral("测试数据")}},
                    }},
                    {QStringLiteral("panelSettings"), fake.panelSettings},
                }},
                {QStringLiteral("protocol"), QJsonObject{
                    {QStringLiteral("current"), QStringLiteral("auto")},
                    {QStringLiteral("available"), QJsonArray{
                        QJsonObject{{QStringLiteral("key"), QStringLiteral("auto")}, {QStringLiteral("label"), QStringLiteral("自动")}},
                    }},
                }},
            };
        };
        host.controlConnection = [&fake](const QString &action, const QString &kind, const QJsonObject &settings,
                                          const QString &, QString *) {
            if (action == "configure" && kind == "modbus") {
                fake.lastSettings = settings;
                auto config = fake.panelSettings.value(kind).toObject();
                for (auto it = settings.constBegin(); it != settings.constEnd(); ++it)
                    config.insert(it.key(), it.value());
                fake.panelSettings.insert(kind, config);
            } else if (action == QLatin1String("connect")) {
                fake.lastKind = kind;
                fake.lastSettings = settings;
                fake.status = QStringLiteral("connected");
                fake.kind = kind;
                ++fake.session;
            } else if (action == QLatin1String("disconnect")) {
                fake.status = QStringLiteral("disconnected");
            }
            return true;
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));

    RemoteVelixPanel panel;
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    panel.setEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(server.listeningPort()), cfg.accessKey, 50);
    QString err;
    QVERIFY(panel.open(&err));

    auto *kindBox = panel.findChild<QComboBox *>(QStringLiteral("remoteDeviceKind"));
    auto *connectBtn = panel.findChild<QPushButton *>(QStringLiteral("popoverConnect"));
    const auto closeSession = qScopeGuard([&panel] { panel.remoteSource()->close(); });
    auto *modbusMode = panel.findChild<QComboBox *>(QStringLiteral("remoteModbusMode"));
    auto *modbusHost = panel.findChild<QLineEdit *>(QStringLiteral("remoteModbusHost"));
    auto *modbusTcpPort = panel.findChild<QSpinBox *>(QStringLiteral("remoteModbusTcpPort"));
    auto *modbusSlave = panel.findChild<QSpinBox *>(QStringLiteral("remoteModbusSlave"));
    auto *modbusInterval = panel.findChild<QSpinBox *>(QStringLiteral("remoteModbusInterval"));
    auto *modbusBase = panel.findChild<QComboBox *>(QStringLiteral("remoteModbusBase"));
    auto *modbusPort = panel.findChild<QComboBox *>(QStringLiteral("remoteModbusPort"));
    auto *modbusBaud = panel.findChild<QComboBox *>(QStringLiteral("remoteModbusBaud"));
    QVERIFY(kindBox && connectBtn && modbusMode && modbusHost && modbusTcpPort && modbusSlave
            && modbusInterval && modbusBase && modbusPort && modbusBaud);

    QTRY_COMPARE_WITH_TIMEOUT(kindBox->currentData().toString(), QStringLiteral("modbus"), 3000);
    QCOMPARE(modbusMode->currentData().toString(), QStringLiteral("rtu"));
    QCOMPARE(modbusBaud->currentText(), QStringLiteral("115200"));
    QVERIFY(modbusPort->isVisible());
    QVERIFY(!modbusHost->isVisible());

    auto *registers = panel.findChild<QPushButton *>("modbusGroupRegisters");
    QVERIFY(registers && registers->isEnabled());
    QSignalSpy edits(&panel, &RemoteVelixPanel::editRegistersRequested);
    registers->click();
    QCOMPARE(edits.takeFirst().first().toBool(), false);
    panel.setRemoteGroup(true);
    registers->click();
    QCOMPARE(edits.takeFirst().first().toBool(), true);
    const auto original = panel.remoteModbusSettings();
    const auto generation = panel.registerGeneration();
    const QJsonArray changed{QJsonObject{{"name", "P2"}, {"address", 23}}};
    panel.setRemoteGroup(false);
    panel.setRemoteGroup(true);
    panel.saveRemotePoints(changed, original, generation);
    QVERIFY(connectBtn->isEnabled());
    QVERIFY(fake.lastSettings.isEmpty());
    // 在客户端发起保存前模拟服务端已经被另一个客户端修改，快照尚未到达。
    auto competing = original;
    competing.insert("points", QJsonArray{QJsonObject{{"address", 99}}});
    fake.panelSettings.insert("modbus", competing);
    QSignalSpy feedback(&panel, &ConnectionPanel::message);
    panel.saveRemotePoints(changed, original, panel.registerGeneration());
    QTRY_VERIFY_WITH_TIMEOUT(!feedback.isEmpty(), 3000);
    QVERIFY(fake.lastSettings.isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(panel.remoteModbusSettings(), competing, 3000);
    panel.saveRemotePoints(changed, competing, panel.registerGeneration());
    QTRY_COMPARE_WITH_TIMEOUT(panel.remoteModbusSettings().value("points").toArray(), changed, 3000);
    QCOMPARE(fake.lastSettings.size(), 1);
    QCOMPARE(fake.status, QStringLiteral("disconnected"));
    QTRY_VERIFY(connectBtn->isEnabled());

    // 远程点表下拉框：本地工作台显示本地点表并触发 localPresetSelected，远端工作台显示远端点表并保存回服务端
    auto *presetBox = panel.findChild<QComboBox *>(QStringLiteral("remoteModbusPointPreset"));
    QVERIFY(presetBox);
    panel.setLocalModbusPresets({QStringLiteral("本地A"), QStringLiteral("本地B")}, 0);
    panel.setRemoteGroup(false);
    QCOMPARE(presetBox->currentText(), QStringLiteral("本地A"));
    QSignalSpy localSelected(&panel, &RemoteVelixPanel::localPresetSelected);
    emit presetBox->activated(1);
    QCOMPARE(localSelected.count(), 1);
    QCOMPARE(localSelected.takeFirst().first().toInt(), 1);

    auto withPresets = competing;
    const QJsonArray remotePreset1{QJsonObject{{"name", "R1"}, {"address", 11}}};
    const QJsonArray remotePreset2{QJsonObject{{"name", "R2"}, {"address", 22}}};
    withPresets.insert(QStringLiteral("pointPresets"), QJsonArray{
        QJsonObject{{"name", "远端1"}, {"points", remotePreset1}},
        QJsonObject{{"name", "远端2"}, {"points", remotePreset2}},
    });
    withPresets.insert(QStringLiteral("activePointPreset"), 0);
    withPresets.insert(QStringLiteral("points"), remotePreset1);
    fake.panelSettings.insert(QStringLiteral("modbus"), withPresets);
    panel.setRemoteGroup(true);
    QTRY_COMPARE_WITH_TIMEOUT(presetBox->currentText(), QStringLiteral("远端1"), 3000);
    emit presetBox->activated(1);
    QTRY_COMPARE_WITH_TIMEOUT(panel.remoteModbusSettings().value(QStringLiteral("activePointPreset")).toInt(), 1, 3000);
    QCOMPARE(panel.remoteModbusSettings().value(QStringLiteral("points")).toArray(), remotePreset2);

    // 切到 Modbus TCP 并修改参数后连接，应下发准确的设置补丁且不覆盖测点表 points
    const int tcpIdx = modbusMode->findData(QStringLiteral("tcp"));
    QVERIFY(tcpIdx >= 0);
    modbusMode->setCurrentIndex(tcpIdx);
    emit modbusMode->activated(tcpIdx);
    QVERIFY(modbusHost->isVisible());
    modbusHost->setText(QStringLiteral("10.0.0.25"));
    emit modbusHost->textEdited(modbusHost->text());
    modbusTcpPort->setValue(1502);
    modbusSlave->setValue(3);
    modbusInterval->setValue(250);
    modbusBase->setCurrentIndex(1);
    emit modbusBase->activated(1);

    connectBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(fake.lastKind, QStringLiteral("modbus"), 3000);
    QCOMPARE(fake.lastSettings.value(QStringLiteral("mode")).toString(), QStringLiteral("tcp"));
    QCOMPARE(fake.lastSettings.value(QStringLiteral("host")).toString(), QStringLiteral("10.0.0.25"));
    QCOMPARE(fake.lastSettings.value(QStringLiteral("tcpPort")).toInt(), 1502);
    QCOMPARE(fake.lastSettings.value(QStringLiteral("slave")).toInt(), 3);
    QCOMPARE(fake.lastSettings.value(QStringLiteral("intervalMs")).toInt(), 250);
    QCOMPARE(fake.lastSettings.value(QStringLiteral("addressBase")).toInt(), 1);
    QVERIFY(!fake.lastSettings.contains(QStringLiteral("points")));

    // 服务端处理连接后，等待客户端收到下一帧状态快照再检查控件。
    QTRY_COMPARE_WITH_TIMEOUT(connectBtn->text(), QStringLiteral("断开远端设备"), 3000);
    QTRY_VERIFY(connectBtn->isEnabled());
    QVERIFY(!registers->isEnabled());
    panel.setRemoteGroup(false);
    QVERIFY(registers->isEnabled());
    // 断开后切换 SSH 并修改主机
    connectBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(connectBtn->text(), QStringLiteral("连接远端设备"), 3000);

    const int sshIdx = kindBox->findData(QStringLiteral("ssh"));
    QVERIFY(sshIdx >= 0);
    kindBox->setCurrentIndex(sshIdx);
    emit kindBox->activated(sshIdx);
    auto *sshHost = panel.findChild<QLineEdit *>(QStringLiteral("remoteSshHost"));
    QVERIFY(sshHost);
    QCOMPARE(sshHost->text(), QStringLiteral("192.168.1.50"));
    sshHost->setText(QStringLiteral("192.168.1.99"));
    emit sshHost->textEdited(sshHost->text());
    connectBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(fake.lastKind, QStringLiteral("ssh"), 3000);
    QCOMPARE(fake.lastSettings.value(QStringLiteral("host")).toString(), QStringLiteral("192.168.1.99"));

}

QTEST_MAIN(RemoteVelixPanelTest)
#include "tst_remotevelixpanel.moc"

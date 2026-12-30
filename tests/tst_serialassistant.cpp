// 串口助手：接收区跟着终端本体转发的数据显示(文本 / 十六进制、发出去的)，十六进制发送、定时发送
#include <QtTest>

#include <QAction>
#include <QComboBox>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include "comm/datasource.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "ui/connection/serialpanel.h"
#include "ui/connection/modbuspanel.h"
#include <QDialog>
#include <QCheckBox>
#include <QTableView>
#include <QScopeGuard>
#include "ui/connection/networkpanels.h"
#include "../examples/device/static_sync.h"
#include <QClipboard>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QLineEdit>
#include <QMenu>
#include <QToolButton>
#include <QWheelEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTimer>

#include <algorithm>

#include "ui/consolepanel.h"
#include "ui/consoletile.h"
#include "ui/serialassistanttile.h"
#include "ui/terminalview.h"

class TestSerialAssistant : public QObject
{
    Q_OBJECT

private:
    static QPushButton *button(QWidget *tile, const QString &text)
    {
        for (QPushButton *b : tile->findChildren<QPushButton *>())
            if (b->text() == text)
                return b;
        return nullptr;
    }
    static QAction *action(QWidget *tile, const QString &text)
    {
        for (QAction *a : tile->findChildren<QAction *>())
            if (a->text() == text)
                return a;
        return nullptr;
    }
    static QString shownText(SerialAssistantTile *tile)
    {
        // 显示攒 30 ms 一起写：等攒的都写完(CI 机器慢，不能只等固定时间)
        QTest::qWait(40);
        QElapsedTimer waited;
        waited.start();
        const auto flushing = [tile] {
            const auto timers = tile->findChildren<QTimer *>();
            return std::any_of(timers.cbegin(), timers.cend(), [](QTimer *t) { return t->isActive() && t->isSingleShot(); });
        };
        while (flushing() && waited.elapsed() < 3000)
            QTest::qWait(10);
        return tile->findChild<QPlainTextEdit *>()->toPlainText();
    }

private slots:
    void independentRegisterDrafts()
    {
        ModbusPanel local;
        auto original = local.saveSettings();
        auto remote = Modbus::rangePoints(Modbus::Function::HoldingRegisters, 41, 1, Modbus::ValueType::UInt16);
        for (bool commit : {false, true}) {
            QTimer::singleShot(0, &local, [commit] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                const auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
                auto *model = dialog->findChild<QTableView *>("registerTable")->model();
                QCOMPARE(model->index(0, 1).data().toInt(), 42);
                QVERIFY(model->setData(model->index(0, 1), 100));
                if (commit) dialog->accept();
            });
            QCOMPARE(ModbusPanel::editPointTable(&local, remote, 1, "Remote"), commit);
            QCOMPARE(remote.first().address, commit ? 99 : 41);
            QCOMPARE(local.saveSettings(), original);
        }
    }

    void registerEditor()
    {
        ModbusPanel panel;
        ModbusConfig cfg;
        cfg.addressBase = 1;
        cfg.points = Modbus::rangePoints(Modbus::Function::HoldingRegisters, 0, 3, Modbus::ValueType::UInt16);
        cfg.points[0].name = "转速";
        cfg.points[0].unit = "rpm";
        cfg.points[2].unit = "V";
        panel.loadSettings(cfg.toJson());
        auto *open = button(&panel, QStringLiteral("编辑点表…"));
        QVERIFY(open);
        QTimer::singleShot(0, &panel, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
            auto *view = dialog->findChild<QTableView *>("registerTable");
            auto *advanced = dialog->findChild<QCheckBox *>("registerAdvanced");
            auto *search = dialog->findChild<QLineEdit *>("registerSearch");
            QVERIFY(view && advanced && search);
            auto *model = view->model();
            QCOMPARE(model->columnCount(), 6);
            QVERIFY(view->isColumnHidden(4));
            QVERIFY(view->isColumnHidden(5));
            QCOMPARE(model->index(0, 1).data().toInt(), 1);
            QCOMPARE(model->index(0, 0).data().toString(), QString("保持寄存器"));
            QCOMPARE(model->index(0, 2).data().toString(), QString("uint16"));
            QCOMPARE(model->index(0, 3).data().toString(), QString("—"));
            search->setText("1");
            QVERIFY(!view->isRowHidden(0));
            QVERIFY(view->isRowHidden(1));
            search->clear();
            view->selectRow(1);
            button(dialog, "删除选中")->click();
            QCOMPARE(model->rowCount(), 2);
            QVERIFY(model->setData(model->index(1, 2), int(Modbus::ValueType::Float32)));
            QCOMPARE(model->index(1, 3).data().toString(), QString("ABCD"));
            QVERIFY(model->setData(model->index(1, 1), 65536));
            QVERIFY(!button(dialog, "保存")->isEnabled());
            QVERIFY(model->setData(model->index(1, 1), 1));
            QVERIFY(model->index(1, 1).data(Qt::ToolTipRole).toString().contains("重叠"));
            QVERIFY(model->setData(model->index(1, 1), 3));
            QVERIFY(model->setData(model->index(1, 0), int(Modbus::Function::InputRegisters)));
            QCOMPARE(model->index(1, 0).data().toString(), QString("输入寄存器"));
            advanced->click();
            QVERIFY(model->setData(model->index(1, 4), 0.125));
            QCOMPARE(model->index(1, 4).data().toString(), QString("0.125"));
            button(dialog, "保存")->click();
        });
        open->click();
        QCOMPARE(panel.points().size(), 2);
        QCOMPARE(panel.points()[0].unit, QString("rpm"));
        QCOMPARE(panel.points()[0].name, QString("转速"));
        QCOMPARE(panel.points()[1].unit, QString("V"));
        QCOMPARE(panel.points()[1].address, 2);
        QCOMPARE(panel.points()[1].scale, 0.125);
        QTimer::singleShot(0, &panel, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            QVERIFY(dialog->findChild<QCheckBox *>("registerAdvanced")->isChecked());
            auto *view = dialog->findChild<QTableView *>("registerTable");
            view->selectAll();
            button(dialog, "删除选中")->click();
            QCOMPARE(view->model()->rowCount(), 0);
        });
        open->click();
        QCOMPARE(panel.points().size(), 2);
    }

    void registerEditorPreservesCommands()
    {
        ModbusPanel panel;
        ModbusConfig cfg;
        cfg.points = Modbus::rangePoints(Modbus::Function::HoldingRegisters, 5403, 2, Modbus::ValueType::UInt16);
        cfg.points[0].name = "5403";  // 纯数字的旧名称也可能被指令引用
        cfg.points[0].scale = 0.5;
        cfg.points[1].name = "转速";
        cfg.points[1].type = Modbus::ValueType::Float32;
        cfg.points[1].order = Modbus::WordOrder::CDAB;
        Modbus::Point coil;
        coil.function = Modbus::Function::Coils;
        coil.address = 5402;
        cfg.points.append(coil);
        panel.loadSettings(cfg.toJson());
        auto *open = button(&panel, QStringLiteral("编辑点表…"));
        QVERIFY(open);
        for (int base : {0, 1}) {
            panel.setAddressBase(base);
            QTimer::singleShot(0, &panel, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                const auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
                auto *model = dialog->findChild<QTableView *>("registerTable")->model();
                QCOMPARE(model->index(0, 1).data().toInt(), 5403 + base);
                QCOMPARE(model->index(2, 1).data().toInt(), 5402 + base);
                button(dialog, "保存")->click();
            });
            open->click();
            const auto saved = ModbusConfig::fromJson(panel.saveSettings());
            QCOMPARE(Modbus::pointsToJson(saved.points), Modbus::pointsToJson(cfg.points));
            for (const auto &line : QStringList{"W 5403 300", "W 转速 123.5", "R 转速", "R 45404", "W 05403 1"}) {
                Modbus::CommandRequest oldRequest, newRequest;
                QString error;
                QVERIFY2(Modbus::parseCommand(line, cfg.points, &oldRequest, &error, 0), qPrintable(error));
                QVERIFY2(Modbus::parseCommand(line, saved.points, &newRequest, &error, base), qPrintable(error));
                QCOMPARE(newRequest.pdu, oldRequest.pdu);
            }
        }
    }

    void staticQuerySettings()
    {
        SerialPanel serial;
        QVERIFY(serial.startupQuery().isEmpty());
        serial.loadSettings({{"port", "test-a"}, {"queryStaticOnConnect", true}});
        QCOMPARE(serial.startupQuery(), QByteArray("?INFO\r\n"));
        auto *command = serial.findChild<QLineEdit *>("staticQueryCommand");
        QVERIFY(command && command->isEnabled());
        command->setText("   ");
        QVERIFY(serial.startupQuery().isEmpty());
        command->setText("#GETVAL");
        const auto custom = serial.saveSettings();
        serial.loadSettings({{"port", "test-a"}, {"queryStaticOnConnect", true}});
        const auto saved = serial.saveSettings();
        serial.refreshPorts();
        QCOMPARE(serial.startupQuery(), QByteArray("?INFO\r\n"));
        serial.loadSettings({{"port", "test-a"}});
        QVERIFY(serial.startupQuery().isEmpty());
        serial.loadSettings(custom);
        QCOMPARE(serial.startupQuery(), QByteArray("#GETVAL\r\n"));
        serial.loadSettings(saved);
        QCOMPARE(serial.startupQuery(), QByteArray("?INFO\r\n"));
        auto *option = serial.findChild<QCheckBox *>("queryStaticOnConnect");
        QVERIFY(option && option->isChecked());
        serial.setConnected(true);
        QVERIFY(!option->isEnabled());
        QVERIFY(!command->isEnabled());
        serial.setConnected(false);
        for (auto *box : serial.findChildren<QComboBox *>())
            if (box->currentText() == "test-a")
                box->setEditText("test-b");
        QVERIFY(serial.startupQuery().isEmpty());
        QVERIFY(TcpServerPanel().startupQuery().isEmpty());
        QVERIFY(UdpPanel().startupQuery().isEmpty());
    }

    void staticQueryRoundTrip()
    {
        QTcpServer board;
        QVERIFY(board.listen(QHostAddress::LocalHost));
        TcpClientPanel client;
        client.loadSettings({{"host", "127.0.0.1"}, {"port", board.serverPort()}});
        QVERIFY(client.startupQuery().isEmpty());
        auto *option = client.findChild<QCheckBox *>("queryStaticOnConnect");
        QVERIFY(option);
        option->setChecked(true);
        const auto settings = client.saveSettings();
        client.findChild<QLineEdit *>()->setText("localhost");
        QVERIFY(client.startupQuery().isEmpty());
        client.loadSettings(settings);
        auto *source = client.source();
        ChannelStore store(100);
        StreamDecoder decoder;
        connect(source, &DataSource::opened, this, [&] {
            decoder.reset();
            store.beginStaticSession("loopback");
            const auto query = client.startupQuery();
            if (!query.isEmpty())
                source->write(query);
        });
        connect(source, &DataSource::closed, &store, &ChannelStore::endStaticSession);
        connect(source, &DataSource::bytesReceived, &decoder, [&](const QByteArray &data) { decoder.feed(data); });
        connect(&decoder, &StreamDecoder::deviceIdReceived, &store, &ChannelStore::identifyStaticDevice);
        connect(&decoder, &StreamDecoder::staticValuesReceived, &store, &ChannelStore::setStaticValues);
        QSignalSpy ids(&decoder, &StreamDecoder::deviceIdReceived);
        VelixStaticState state{2, 0, 1500};
        char response[192];
        QCOMPARE(velix_static_query("#GETVALX", 8, response, sizeof response, &state), size_t(0));
        QCOMPARE(velix_static_query("#GETVAL", 7, response, 4, &state), size_t(0));
        for (int attempt = 1; attempt <= 2; ++attempt) {
            if (attempt == 2) {
                client.findChild<QLineEdit *>("staticQueryCommand")->setText("#GETVAL");
                client.loadSettings(client.saveSettings());
            }
            QString error;
            QVERIFY2(client.open(&error), qPrintable(error));
            QTRY_VERIFY(board.hasPendingConnections());
            auto *peer = board.nextPendingConnection();
            QTRY_VERIFY(peer->canReadLine());
            const auto request = peer->readLine();
            QCOMPARE(request, attempt == 1 ? QByteArray("?INFO\r\n") : QByteArray("#GETVAL\r\n"));
            const auto n = velix_static_query(request.constData(), size_t(request.size()), response, sizeof response, &state);
            QVERIFY(n > 0);
            peer->write(response, qint64(n));
            QTRY_COMPARE(ids.size(), attempt);
            QTRY_COMPARE(store.staticChannelCount(), 3);
            QTRY_VERIFY(!store.channel(2).stale);
            QCOMPARE(store.channel(2).unit, QString("rpm"));
            QCOMPARE(store.latestValue(2), float(state.target_rpm));
            QCOMPARE(velix_static_changes(response, sizeof response, &state, &state), size_t(0));
            const auto previous = state;
            state.target_rpm += 100;
            const auto delta = velix_static_changes(response, sizeof response, &previous, &state);
            QCOMPARE(QByteArray(response, qsizetype(delta)).count("#VAL"), 1);
            peer->write(response, qint64(delta));
            QTRY_COMPARE(store.latestValue(2), float(state.target_rpm));
            QCOMPARE(store.latestValue(0), 2.0f);
            QCOMPARE(peer->bytesAvailable(), 0);
            source->close();
            QTRY_VERIFY(store.channel(2).stale);
        }
    }

    void receiveTextAndHex()
    {
        ConsolePanel console;
        SerialAssistantTile tile(QStringLiteral("串口助手"), &console);
        console.appendReceivedBytes("OK\r\n");
        console.appendReceivedText(QStringLiteral("OK"), true);
        console.appendSent(QStringLiteral("AT"));
        QCOMPARE(shownText(&tile), QStringLiteral("OK\n→ AT\n"));

        // HEX 显示只影响这个控件，终端照旧
        button(&tile, QStringLiteral("HEX"))->setChecked(true);
        console.appendReceivedBytes(QByteArray::fromHex("AA5501"));
        console.appendReceivedText(QStringLiteral("忽略"), true);
        QVERIFY2(shownText(&tile).endsWith(QStringLiteral("AA 55 01 ")), qPrintable(shownText(&tile)));
        QVERIFY(!console.hexMode());
    }

    void historyWheelAndQuickSend()
    {
        ConsolePanel console;
        SerialAssistantTile tile(QStringLiteral("串口助手"), &console);
        auto *input = tile.findChild<QLineEdit *>();
        input->setText("e");
        QTest::keyClick(input, Qt::Key_Return);
        input->setText("draft");
        auto wheel = [input](int delta) {
            QWheelEvent event({}, {}, {}, QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(input, &event);
        };
        wheel(120);
        QCOMPARE(input->text(), "e");
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->text(), "draft");
        QTest::keyClick(input, Qt::Key_Up);
        wheel(-120);
        QCOMPARE(input->text(), "draft");

        QSignalSpy sent(&console, &ConsolePanel::manualSendRequested);
        QTimer::singleShot(0, &tile, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu);
            const auto close = qScopeGuard([menu] { menu->close(); });
            auto *quick = menu->findChild<QToolButton *>();
            QVERIFY(quick);
            QTest::mouseClick(quick, Qt::LeftButton);
            QTest::mouseClick(quick, Qt::LeftButton);
            QVERIFY(menu->isVisible());
            QCOMPARE(input->text(), "draft");
            auto *fill = menu->findChild<QPushButton *>();
            QVERIFY(fill);
            QTest::mouseClick(fill, Qt::LeftButton);
            QVERIFY(!menu->isVisible());
        });
        input->actions().first()->trigger();
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.first().first().toByteArray(), QByteArray("e\r\n"));
        QCOMPARE(input->text(), "e");
    }

    void hexAndTimedSend()
    {
        ConsolePanel console;
        SerialAssistantTile tile(QStringLiteral("串口助手"), &console);
        QList<QPair<QByteArray, QString>> sent;
        connect(&console, &ConsolePanel::manualSendRequested, this,
                [&sent](const QByteArray &data, const QString &shown) { sent.append({data, shown}); });
        auto *input = tile.findChild<QLineEdit *>();
        input->setText(QStringLiteral("AT\\x01"));
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(sent.size(), 1);
        QCOMPARE(sent.at(0).first, QByteArray("AT\x01\r\n"));

        // 十六进制发送：不加行尾，终端里显示 "AA 55 01"
        action(&tile, QStringLiteral("十六进制发送"))->setChecked(true);
        input->setText(QStringLiteral("0xAA, 0x55 1"));
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.at(1).first, QByteArray::fromHex("AA5501"));
        QCOMPARE(sent.at(1).second, QStringLiteral("AA 55 01"));
        input->setText(QStringLiteral("XYZ"));  // 写错了：不发，接收区提示
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(sent.size(), 2);
        QVERIFY(shownText(&tile).contains(QStringLiteral("XYZ")));

        // 定时发送：没连接(主窗口回 false)就自己停下
        int timed = 0;
        bool connected = true;
        connect(&console, &ConsolePanel::timedSendRequested, this,
                [&](const QByteArray &, const QString &, bool *ok) { ++timed; *ok = connected; });
        input->setText(QStringLiteral("01"));
        QAction *timer = action(&tile, QStringLiteral("定时发送"));
        timer->setChecked(true);
        QCOMPARE(timed, 1);  // 勾上马上发一次
        connected = false;
        QTRY_VERIFY_WITH_TIMEOUT(!timer->isChecked(), 3000);
        QVERIFY(shownText(&tile).contains(QStringLiteral("定时发送已停止")));
    }

    void automationLogsAndToggle()
    {
        ConsolePanel console;
        SerialAssistantTile tile(QStringLiteral("串口助手"), &console);

        // 默认开启显示流程日志：带 ⚙ 标记显示
        QAction *showAuto = action(&tile, QStringLiteral("显示流程日志"));
        QVERIFY(showAuto);
        QVERIFY(showAuto->isChecked());
        console.appendAutomation(QStringLiteral("开始流程「固件更新」"));
        console.appendAutomation(QStringLiteral("Flash 升级完成"), QStringLiteral("success"));
        const QString first = shownText(&tile);
        QVERIFY2(first.contains(QStringLiteral("⚙ 开始流程「固件更新」")), qPrintable(first));
        QVERIFY2(first.contains(QStringLiteral("⚙ Flash 升级完成")), qPrintable(first));

        // 关掉开关后不再追加流程日志，收发照常
        showAuto->setChecked(false);
        console.appendAutomation(QStringLiteral("这条不显示"));
        console.appendSent(QStringLiteral("AT"));
        const QString second = shownText(&tile);
        QVERIFY(!second.contains(QStringLiteral("这条不显示")));
        QVERIFY(second.contains(QStringLiteral("→ AT")));

        // 保存与恢复配置
        const QJsonObject saved = tile.toJson();
        QCOMPARE(saved.value("settings").toObject().value("showAutomation").toBool(true), false);
        SerialAssistantTile restored(QStringLiteral("串口助手"), &console);
        restored.loadJson(saved);
        QVERIFY(!action(&restored, QStringLiteral("显示流程日志"))->isChecked());
    }

    void consoleTileBehavesLikeRealTerminal()
    {
        ConsolePanel console;
        QVERIFY(console.terminalMode());
        // 兼容旧布局：即使传入 terminal.on = false，终端控件也始终保持纯终端模式
        console.loadSettings(QJsonObject{{"terminal", QJsonObject{{"on", false}, {"implicitCr", true}}}});
        QVERIFY(console.terminalMode());
        QVERIFY(console.terminalScreen()->implicitCr());
        console.terminalScreen()->setImplicitCr(false);

        ConsoleTile tile(QStringLiteral("终端"), &console);
        QVERIFY2(tile.findChildren<QLineEdit *>().isEmpty(), "终端控件不应包含独立输入框");
        QVERIFY2(tile.findChildren<QPlainTextEdit *>().isEmpty(), "终端控件不应包含普通日志文本框");
        auto *view = tile.findChild<TerminalView *>();
        QVERIFY(view);
        QCOMPARE(view->screen(), console.terminalScreen());

        tile.resize(520, 320);
        tile.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tile));
        QVERIFY(view->isVisible());

        // 直接在终端视图上按键：逐键发送原始终端字节
        QByteArray sent;
        connect(&console, &ConsolePanel::terminalInput, this, [&sent](const QByteArray &bytes) { sent += bytes; });
        view->setFocus();
        QTest::keyClicks(view, QStringLiteral("ls"));
        QTest::keyClick(view, Qt::Key_Return);
        QTest::keyClick(view, Qt::Key_Tab);
        QTest::keyClick(view, Qt::Key_Up);
        QCOMPARE(sent, QByteArray("ls\r\t\x1b[A"));

        // 历史回卷期间收到新输出，视口保持锚定不跳回底部
        auto *sb = view->findChild<QScrollBar *>();
        QVERIFY(sb);
        for (int i = 0; i < 80; ++i)
            console.feedTerminal(QStringLiteral("line%1\r\n").arg(i, 2, 10, QLatin1Char('0')).toUtf8());
        QApplication::processEvents();
        QVERIFY(sb->isVisible());
        QVERIFY(sb->maximum() > 0);
        QTest::keyClick(view, Qt::Key_PageUp, Qt::ShiftModifier);
        const int oldMax = sb->maximum();
        const int scrolledFromBottom = oldMax - sb->value();
        QVERIFY(scrolledFromBottom > 0);
        console.feedTerminal("more1\r\nmore2\r\nmore3\r\n");
        QCOMPARE(sb->maximum(), oldMax + 3);
        QCOMPARE(sb->maximum() - sb->value(), scrolledFromBottom + 3);
        view->scrollToBottom();
        QCOMPARE(sb->value(), sb->maximum());

        // 清屏清空屏幕和回卷历史；随后验证双击选词、全选复制与剪贴板粘贴
        console.clearLog();
        QCOMPARE(console.terminalScreen()->historySize(), 0);
        QVERIFY(!sb->isVisible());

        console.feedTerminal("hello_world next\r\n");
        QVERIFY(console.terminalScreen()->lineText(0).startsWith(QStringLiteral("hello_world next")));
        const QFontMetrics fm(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        const int cellW = qMax(1, fm.horizontalAdvance(QLatin1Char('M')));
        const int cellH = qMax(1, fm.height());
        const QPoint wordCenter(6 + 3 * cellW + cellW / 2, 4 + cellH / 2);
        QTest::mouseDClick(view, Qt::LeftButton, Qt::NoModifier, wordCenter);
        QVERIFY(view->hasSelection());
        view->copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("hello_world"));

        view->selectAll();
        view->copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("hello_world next"));

        sent.clear();
        QGuiApplication::clipboard()->setText(QStringLiteral("pwd\n"));
        view->pasteClipboard();
        QCOMPARE(sent, QByteArray("pwd\r"));
    }

    void registerPresets()
    {
        ModbusPanel panel;
        QCOMPARE(panel.presetNames(), QStringList{QStringLiteral("默认点表")});
        QCOMPARE(panel.activePresetIndex(), 0);
        auto *presetBox = panel.findChild<QComboBox *>(QStringLiteral("modbusPointPreset"));
        QVERIFY(presetBox && presetBox->currentText() == QStringLiteral("默认点表"));

        Modbus::Point p1;
        p1.address = 10;
        p1.name = QStringLiteral("转速");
        Modbus::Point p2;
        p2.address = 20;
        p2.name = QStringLiteral("电流");

        QSignalSpy edited(&panel, &ModbusPanel::pointsEdited);
        panel.addPreset(QStringLiteral("电机状态"), {p1, p2});
        QCOMPARE(panel.presetNames(), (QStringList{QStringLiteral("默认点表"), QStringLiteral("电机状态")}));
        QCOMPARE(panel.activePresetIndex(), 1);
        QCOMPARE(presetBox->currentIndex(), 1);
        QCOMPARE(panel.points().size(), 2);
        QCOMPARE(panel.points().at(0).address, 10);
        QCOMPARE(edited.count(), 1);

        // 切回默认点表，测点独立且发 pointsEdited
        emit presetBox->activated(0);
        QCOMPARE(panel.activePresetIndex(), 0);
        QCOMPARE(panel.points().size(), 1);
        QCOMPARE(panel.points().at(0).address, 0);
        QCOMPARE(edited.count(), 2);

        // 重命名并保存再读回
        panel.renamePreset(1, QStringLiteral("驱动器"));
        panel.selectPreset(1);
        const QJsonObject saved = panel.saveSettings();
        ModbusPanel restored;
        restored.loadSettings(saved);
        QCOMPARE(restored.presetNames(), (QStringList{QStringLiteral("默认点表"), QStringLiteral("驱动器")}));
        QCOMPARE(restored.activePresetIndex(), 1);
        QCOMPARE(restored.points().size(), 2);
        QCOMPARE(restored.points().at(1).address, 20);

        // 删除点表：切回剩余点表，且只剩一个时不能再删
        restored.removePreset(1);
        QCOMPARE(restored.presetNames(), QStringList{QStringLiteral("默认点表")});
        QCOMPARE(restored.activePresetIndex(), 0);
        restored.removePreset(0);
        QCOMPARE(restored.presetNames().size(), 1);

        // 兼容旧配置(只有 points，没有 pointPresets)
        ModbusPanel legacy;
        legacy.loadSettings(QJsonObject{{QStringLiteral("points"), Modbus::pointsToJson({p2})}});
        QCOMPARE(legacy.presetNames(), QStringList{QStringLiteral("默认点表")});
        QCOMPARE(legacy.points().size(), 1);
        QCOMPARE(legacy.points().at(0).address, 20);
    }
};

QTEST_MAIN(TestSerialAssistant)
#include "tst_serialassistant.moc"

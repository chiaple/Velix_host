// 串口助手：接收区跟着终端本体转发的数据显示(文本 / 十六进制、发出去的)，十六进制发送、定时发送
#include <QtTest>

#include <QAction>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>

#include "ui/consolepanel.h"
#include "ui/serialassistanttile.h"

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
        QTest::qWait(60);  // 显示攒 30 ms 一起写
        return tile->findChild<QPlainTextEdit *>()->toPlainText();
    }

private slots:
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
};

QTEST_MAIN(TestSerialAssistant)
#include "tst_serialassistant.moc"

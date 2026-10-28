// 终端屏幕(TerminalScreen)：喂设备的输出，看格子对不对；按键翻成的字节对不对
#include <QSignalSpy>
#include <QTest>

#include "data/terminalscreen.h"

class TestTerminal : public QObject
{
    Q_OBJECT

private slots:
    void textAndNewlines();
    void colorsAndAttributes();
    void cursorControl();
    void wideCharacters();
    void history();
    void keys();
    void enterAndBackspaceSettings();
    void repliesToDevice();
    void resizeKeepsText();
    void garbageAndResizeDoNotCrash();
    void localEchoShowsOnlyText();
};

// 收集 output 信号发出的字节
static QByteArray collect(TerminalScreen &screen, const std::function<void()> &action)
{
    QByteArray out;
    QObject context;
    QObject::connect(&screen, &TerminalScreen::output, &context, [&](const QByteArray &bytes) { out += bytes; });
    action();
    return out;
}

void TestTerminal::textAndNewlines()
{
    TerminalScreen screen(5, 20);
    QSignalSpy changed(&screen, &TerminalScreen::changed);
    screen.feed("hello\r\nworld");
    QCOMPARE(screen.lineText(0), QString("hello"));
    QCOMPARE(screen.lineText(1), QString("world"));
    QCOMPARE(screen.cursor(), QPoint(5, 1));
    QCOMPARE(changed.size(), 1);

    // 分几次喂(串口一次只来几个字节)也一样
    screen.reset();
    screen.feed("ab");
    screen.feed("c\r");
    screen.feed("\nd");
    QCOMPARE(screen.lineText(0), QString("abc"));
    QCOMPARE(screen.lineText(1), QString("d"));
}

void TestTerminal::colorsAndAttributes()
{
    TerminalScreen screen(5, 20);
    screen.feed("\x1b[31mR\x1b[0mN\x1b[1;4mB\x1b[7mV\x1b[0m");
    const TerminalScreen::Cell red = screen.cell(0, 0);
    QCOMPARE(red.text, QString("R"));
    QVERIFY(red.fg.isValid());
    QVERIFY(red.fg.red() > 100 && red.fg.green() < 100);  // 红色
    QVERIFY(!screen.cell(0, 1).fg.isValid());               // 恢复默认颜色
    QVERIFY(screen.cell(0, 2).bold);
    QVERIFY(screen.cell(0, 2).underline);
    QVERIFY(screen.cell(0, 3).reverse);
    // 24 位真彩色
    screen.feed("\r\n\x1b[38;2;10;20;30mX");
    QCOMPARE(screen.cell(1, 0).fg, QColor(10, 20, 30));
}

void TestTerminal::cursorControl()
{
    TerminalScreen screen(5, 20);
    // 退格：单片机 shell 删字常用 "\b \b"
    screen.feed("abc\b \b");
    QCOMPARE(screen.lineText(0), QString("ab"));
    QCOMPARE(screen.cursor(), QPoint(2, 0));
    // \r 回到行首覆盖；ESC[K 清到行尾
    screen.feed("\rXY\x1b[K");
    QCOMPARE(screen.lineText(0), QString("XY"));
    // 光标定位 ESC[行;列H(从 1 数)
    screen.feed("\x1b[3;5HZ");
    QCOMPARE(screen.cell(2, 4).text, QString("Z"));
    // 清屏 ESC[2J
    screen.feed("\x1b[2J");
    QCOMPARE(screen.lineText(0), QString());
    QCOMPARE(screen.lineText(2), QString());
    // 隐藏 / 显示光标
    screen.feed("\x1b[?25l");
    QVERIFY(!screen.cursorVisible());
    screen.feed("\x1b[?25h");
    QVERIFY(screen.cursorVisible());
}

void TestTerminal::wideCharacters()
{
    TerminalScreen screen(5, 20);
    screen.feed(QStringLiteral("中a").toUtf8());
    QCOMPARE(screen.cell(0, 0).text, QString("中"));
    QCOMPARE(screen.cell(0, 0).width, 2);
    QCOMPARE(screen.cell(0, 1).width, 0);  // 后半格
    QCOMPARE(screen.cell(0, 2).text, QString("a"));
    QCOMPARE(screen.lineText(0), QStringLiteral("中a"));
    QCOMPARE(screen.cursor(), QPoint(3, 0));
}

void TestTerminal::history()
{
    TerminalScreen screen(3, 20);
    for (int i = 1; i <= 6; ++i)
        screen.feed(QStringLiteral("line%1\r\n").arg(i).toUtf8());
    // 屏幕 3 行：line5、line6、空行(光标在这)；滚上去了 line1~4
    QCOMPARE(screen.historySize(), 4);
    QCOMPARE(screen.lineText(-1), QString("line4"));
    QCOMPARE(screen.lineText(-4), QString("line1"));
    QCOMPARE(screen.lineText(0), QString("line5"));
    // ESC[3J 清掉历史
    screen.feed("\x1b[3J");
    QCOMPARE(screen.historySize(), 0);
}

void TestTerminal::keys()
{
    TerminalScreen screen(5, 20);
    auto key = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier, const QString &text = QString()) {
        return collect(screen, [&] { QVERIFY(screen.sendKey(k, m, text)); });
    };
    QCOMPARE(key(Qt::Key_A, Qt::NoModifier, "a"), QByteArray("a"));
    QCOMPARE(key(Qt::Key_A, Qt::ShiftModifier, "A"), QByteArray("A"));
    QCOMPARE(key(Qt::Key_unknown, Qt::NoModifier, QStringLiteral("中")), QStringLiteral("中").toUtf8());
    QCOMPARE(key(Qt::Key_Up), QByteArray("\x1b[A"));
    QCOMPARE(key(Qt::Key_Left), QByteArray("\x1b[D"));
    QCOMPARE(key(Qt::Key_Tab), QByteArray("\t"));
    QCOMPARE(key(Qt::Key_Escape), QByteArray("\x1b"));
    // Ctrl+C：macOS 上是真正的 Control 键(Qt 叫 Meta)
#ifdef Q_OS_MACOS
    const Qt::KeyboardModifiers ctrl = Qt::MetaModifier;
#else
    const Qt::KeyboardModifiers ctrl = Qt::ControlModifier;
#endif
    QCOMPARE(key(Qt::Key_C, ctrl), QByteArray("\x03"));
    QCOMPARE(key(Qt::Key_D, ctrl), QByteArray("\x04"));
    // 设备打开了"应用光标键模式"(vim 这类会开)：方向键发 ESC O A
    screen.feed("\x1b[?1h");
    QCOMPARE(key(Qt::Key_Up), QByteArray("\x1bOA"));
    // 不认识的键(比如单按 Shift)：不发
    QVERIFY(!screen.sendKey(Qt::Key_Shift, Qt::ShiftModifier, QString()));
}

void TestTerminal::enterAndBackspaceSettings()
{
    TerminalScreen screen(5, 20);
    auto key = [&](int k) { return collect(screen, [&] { screen.sendKey(k, Qt::NoModifier, QString()); }); };
    QCOMPARE(key(Qt::Key_Return), QByteArray("\r"));  // 默认 \r
    QCOMPARE(key(Qt::Key_Backspace), QByteArray("\x7f"));
    screen.setEnter(TerminalScreen::Enter::CRLF);
    screen.setBackspace(TerminalScreen::Backspace::Bs);
    QCOMPARE(key(Qt::Key_Return), QByteArray("\r\n"));
    QCOMPARE(key(Qt::Key_Backspace), QByteArray("\x08"));
    // 粘贴：换行换成回车键发的
    QCOMPARE(collect(screen, [&] { screen.sendText("ls\nps"); }), QByteArray("ls\r\nps"));
}

void TestTerminal::repliesToDevice()
{
    // 设备问"光标在哪"(ESC[6n)：终端自己回答 ESC[行;列R，要发回给设备
    TerminalScreen screen(5, 20);
    screen.feed("abc");
    QCOMPARE(collect(screen, [&] { screen.feed("\x1b[6n"); }), QByteArray("\x1b[1;4R"));
    QSignalSpy bell(&screen, &TerminalScreen::bell);
    screen.feed("\a");
    QCOMPARE(bell.size(), 1);
}

void TestTerminal::resizeKeepsText()
{
    TerminalScreen screen(5, 20);
    screen.feed("first\r\nsecond");
    screen.resize(8, 40);
    QCOMPARE(screen.rows(), 8);
    QCOMPARE(screen.cols(), 40);
    QCOMPARE(screen.lineText(0), QString("first"));
    QCOMPARE(screen.lineText(1), QString("second"));
    // 变矮：先去掉光标下面的空行(跟真终端一样)，内容还在屏幕上
    screen.resize(2, 40);
    QCOMPARE(screen.lineText(0), QString("first"));
    QCOMPARE(screen.lineText(1), QString("second"));
    // 再写一行：first 滚进历史。变高时从历史拿回来，再变矮又放回历史，不丢
    screen.feed("\r\nthird");
    screen.resize(8, 40);
    QCOMPARE(screen.lineText(0), QString("first"));
    screen.resize(2, 40);
    QCOMPARE(screen.lineText(0), QString("second"));
    QCOMPARE(screen.lineText(1), QString("third"));
    QCOMPARE(screen.lineText(-1), QString("first"));
}

void TestTerminal::garbageAndResizeDoNotCrash()
{
    // 串口上的乱码(波形帧之类)喂进去，再来回改大小：原版 libvterm 有时会直接 abort()(见 README.velix.md)
    TerminalScreen screen(24, 80);
    quint32 seed = 12345;
    auto next = [&seed] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };  // 固定种子，每次结果一样
    for (int round = 0; round < 300; ++round) {
        QByteArray junk(int(next() % 400), Qt::Uninitialized);
        for (char &c : junk)
            c = char(next() & 0xff);
        screen.feed(junk);
        screen.resize(2 + int(next() % 60), 10 + int(next() % 150));
    }
    QVERIFY(screen.rows() >= 2);
}

void TestTerminal::localEchoShowsOnlyText()
{
    QCOMPARE(TerminalScreen::localEcho("ls"), QByteArray("ls"));
    QCOMPARE(TerminalScreen::localEcho("\r"), QByteArray("\r\n"));
    QCOMPARE(TerminalScreen::localEcho("a\r\nb"), QByteArray("a\r\nb"));
    QCOMPARE(TerminalScreen::localEcho("\x7f"), QByteArray("\b \b"));
    QCOMPARE(TerminalScreen::localEcho("\xe4\xb8\xad"), QByteArray("\xe4\xb8\xad"));  // 中文
    // 方向键、终端应答、Tab、Ctrl+C：不显示。方向键原样显示的话，自己的光标会动，设备的重画就全错位了
    QVERIFY(TerminalScreen::localEcho("\x1b[B").isEmpty());
    QVERIFY(TerminalScreen::localEcho("\x1bOA").isEmpty());
    QVERIFY(TerminalScreen::localEcho("\x1b[?1;2c").isEmpty());
    QVERIFY(TerminalScreen::localEcho("\t").isEmpty());
    QVERIFY(TerminalScreen::localEcho("\x03").isEmpty());
}

QTEST_GUILESS_MAIN(TestTerminal)
#include "tst_terminal.moc"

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
    void cursorShapeAndAltScreen();
    void bracketedPasteAndImplicitCr();
    void mouseReportingAndExtraCtrlKeys();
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
    // 串口上的乱码(波形帧之类)和会折行的长行喂进去，再来回改大小。原版 libvterm 在这里会
    // abort() 退出、或者越界读内存(Windows 上直接崩溃)，见 third_party/libvterm/README.velix.md。
    // 固定的几个种子，每次跑的内容一样；最好在 AddressSanitizer 下也跑一遍
    for (quint32 seed = 1; seed <= 20; ++seed) {
        TerminalScreen screen(24, 80);
        auto next = [&seed] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        for (int round = 0; round < 150; ++round) {
            QByteArray data;
            switch (next() % 3) {
            case 0:  // 乱码
                data.resize(int(next() % 400));
                for (char &c : data)
                    c = char(next() & 0xff);
                break;
            case 1:  // 很长的一行(会折成好几行)
                data = QByteArray(int(next() % 600), char('a' + next() % 26)) + "\r\n";
                break;
            default:  // 中文(宽字)和换行
                data = QByteArray("中文宽字测试").repeated(int(next() % 30)) + (next() % 2 ? "\r\n" : "");
                break;
            }
            screen.feed(data);
            screen.resize(2 + int(next() % 60), 10 + int(next() % 150));
        }
        QVERIFY(screen.rows() >= 2);
    }
}

void TestTerminal::cursorShapeAndAltScreen()
{
    TerminalScreen screen(5, 25);
    QCOMPARE(screen.cursorShape(), TerminalScreen::CursorShape::Block);
    QVERIFY(screen.cursorBlink());
    QVERIFY(!screen.inAltScreen());

    // DECSCUSR 光标形态与闪烁
    screen.feed("\x1b[5 q");  // 闪烁竖线
    QCOMPARE(screen.cursorShape(), TerminalScreen::CursorShape::Bar);
    QVERIFY(screen.cursorBlink());
    screen.feed("\x1b[4 q");  // 常亮下划线
    QCOMPARE(screen.cursorShape(), TerminalScreen::CursorShape::Underline);
    QVERIFY(!screen.cursorBlink());
    screen.feed("\x1b[2 q");  // 常亮方块
    QCOMPARE(screen.cursorShape(), TerminalScreen::CursorShape::Block);
    QVERIFY(!screen.cursorBlink());

    // 备用屏幕切入 / 切出
    screen.feed("normal\r\n");
    QCOMPARE(screen.lineText(0), QStringLiteral("normal"));
    screen.feed("\x1b[?1049h\x1b[H");
    QVERIFY(screen.inAltScreen());
    screen.feed("fullscreen_app");
    QCOMPARE(screen.lineText(0), QStringLiteral("fullscreen_app"));
    screen.feed("\x1b[?1049l");
    QVERIFY(!screen.inAltScreen());
    QCOMPARE(screen.lineText(0), QStringLiteral("normal"));
}

void TestTerminal::bracketedPasteAndImplicitCr()
{
    TerminalScreen screen(5, 25);
    QCOMPARE(collect(screen, [&] { screen.sendText(QStringLiteral("hi")); }), QByteArray("hi"));

    // 开启 bracketed paste (?2004h) 后粘贴应包裹 200~ / 201~
    screen.feed("\x1b[?2004h");
    QCOMPARE(collect(screen, [&] { screen.sendText(QStringLiteral("abc\ndef")); }),
             QByteArray("\x1b[200~abc\rdef\x1b[201~"));
    screen.feed("\x1b[?2004l");
    QCOMPARE(collect(screen, [&] { screen.sendText(QStringLiteral("z")); }), QByteArray("z"));

    // implicitCr 默认关闭：单独 \n 只换行不回车
    screen.reset();
    screen.feed("a\nb");
    QCOMPARE(screen.cursor(), QPoint(2, 1));

    // 打开 implicitCr：单独 \n 等效 \r\n；已有 \r\n（即使跨包）不重复加 \r
    screen.setImplicitCr(true);
    QVERIFY(screen.implicitCr());
    screen.reset();
    screen.feed("a\nb");
    QCOMPARE(screen.lineText(0), QStringLiteral("a"));
    QCOMPARE(screen.lineText(1), QStringLiteral("b"));
    QCOMPARE(screen.cursor(), QPoint(1, 1));

    screen.feed("x\r");
    screen.feed("\ny");
    QCOMPARE(screen.lineText(1), QStringLiteral("bx"));
    QCOMPARE(screen.lineText(2), QStringLiteral("y"));
}

void TestTerminal::mouseReportingAndExtraCtrlKeys()
{
    TerminalScreen screen(10, 30);
    auto key = [&](int k, Qt::KeyboardModifiers m) {
        return collect(screen, [&] { QVERIFY(screen.sendKey(k, m, QString())); });
    };
#ifdef Q_OS_MACOS
    const Qt::KeyboardModifiers ctrl = Qt::MetaModifier;
#else
    const Qt::KeyboardModifiers ctrl = Qt::ControlModifier;
#endif
    QCOMPARE(key(Qt::Key_Space, ctrl), QByteArray(1, '\0'));
    QCOMPARE(key(Qt::Key_AsciiCircum, ctrl | Qt::ShiftModifier), QByteArray(1, '\x1e'));
    QCOMPARE(key(Qt::Key_Underscore, ctrl | Qt::ShiftModifier), QByteArray(1, '\x1f'));

    // SGR 任意移动鼠标报告 (?1003;1006h) 与焦点报告 (?1004h)
    screen.feed("\x1b[?1003;1006h\x1b[?1004h");
    QVERIFY(screen.mouseReporting());
    QVERIFY(screen.mouseTrackingMove());
    QCOMPARE(collect(screen, [&] {
        screen.sendMouseMove(2, 4, Qt::NoModifier);
        screen.sendMouseButton(1, true, Qt::NoModifier);
    }), QByteArray("\x1b[<35;5;3M\x1b[<0;5;3M"));
    QCOMPARE(collect(screen, [&] { screen.sendMouseButton(1, false, Qt::NoModifier); }),
             QByteArray("\x1b[<0;5;3m"));
    QCOMPARE(collect(screen, [&] { screen.sendFocus(true); }), QByteArray("\x1b[I"));
    QCOMPARE(collect(screen, [&] { screen.sendFocus(false); }), QByteArray("\x1b[O"));

    screen.reset();
    QVERIFY(!screen.mouseReporting());
    QVERIFY(!screen.mouseTrackingMove());
    QVERIFY(collect(screen, [&] { screen.sendFocus(true); }).isEmpty());
}

QTEST_GUILESS_MAIN(TestTerminal)
#include "tst_terminal.moc"

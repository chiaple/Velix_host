#pragma once

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QString>

#include <memory>

// 终端屏幕：命令行「终端」模式用。设备发来的字节喂进来(feed)，按 VT100 / xterm 的规则执行里面的控制码
// (颜色、光标移动、清行、清屏、全屏程序的备用屏幕……)，得到一个"行 × 列"的字符格子，界面照着画就行。
// 键盘输入也从这里翻成要发给设备的字节(方向键 → ESC [A，Ctrl+C → 0x03……)，通过 output 信号发出去。
//
// 解析用的是 libvterm(third_party/libvterm，MIT 协议，neovim 也在用)，这里把它包成 Qt 的样子：
// 头文件里不出现 libvterm 的类型，用到这个类的地方不用管 libvterm。
// 不含界面代码(放在 velixcore)，单元测试不开窗口也能测
//
// 打个比方：libvterm 就像 LCD 控制器，收到的命令(控制码)改写显存(格子)；界面只负责把显存画出来
class TerminalScreen : public QObject
{
    Q_OBJECT

public:
    // 一格：一个字符(中文这种占两格的，后面那格 width 为 0，界面跳过它)和它的样子
    struct Cell
    {
        QString text;          // 空的 = 空白
        int width = 1;         // 1 普通，2 中文等宽字，0 是宽字的后半格
        QColor fg;             // 前景色；无效(isValid() 为 false) = 用默认文字颜色
        QColor bg;             // 背景色；无效 = 用默认背景
        bool bold = false;
        bool italic = false;
        bool underline = false;
        bool reverse = false;  // 反显：前景背景对调(很多程序用它画选中、光标所在行)
    };

    // 回车键发什么：设备一般认 \r(像真终端)；有的单片机 shell 要 \r\n 或 \n
    enum class Enter { CR, CRLF, LF };
    // 退格键发什么：Linux 一般是 DEL(0x7F)，不少单片机 shell 认 BS(0x08)
    enum class Backspace { Del, Bs };
    // 光标样式（DECSCUSR）
    enum class CursorShape { Block, Underline, Bar };

    explicit TerminalScreen(int rows = 24, int cols = 80, QObject *parent = nullptr);
    ~TerminalScreen() override;

    int rows() const { return m_rows; }
    int cols() const { return m_cols; }
    void resize(int rows, int cols);  // 界面大小变了：改行列数(长行会重新折行)

    // 设备发来的字节(UTF-8)
    void feed(const QByteArray &data);
    void reset();  // 清屏、清历史、恢复默认

    // 格子。row 从 0 到 rows()-1 是现在的屏幕；负数是滚出屏幕上方的历史，-1 是紧挨着屏幕的那一行
    Cell cell(int row, int col) const;
    int historySize() const { return int(m_history.size()); }
    QString lineText(int row) const;  // 一行的文字(去掉行尾空白)，复制、测试用

    QPoint cursor() const;  // x 列、y 行
    bool cursorVisible() const { return m_cursorVisible; }
    CursorShape cursorShape() const { return m_cursorShape; }
    bool cursorBlink() const { return m_cursorBlink; }
    bool inAltScreen() const { return m_altScreen; }
    bool mouseReporting() const { return m_mouseMode != 0; }
    bool mouseTrackingMove() const { return m_mouseTrackingMove; }

    // 键盘：Qt 的按键 + 修饰键 + 输入的文字 → 发给设备的字节，从 output 信号出去。认识这个键返回 true
    bool sendKey(int key, Qt::KeyboardModifiers modifiers, const QString &text);
    void sendText(const QString &text);  // 粘贴：原样发(支持 bracketed paste，换行换成回车键发的东西)
    void sendMouseMove(int row, int col, Qt::KeyboardModifiers modifiers);
    void sendMouseButton(int button, bool pressed, Qt::KeyboardModifiers modifiers);
    void sendFocus(bool focused);

    void setEnter(Enter enter) { m_enter = enter; }
    Enter enter() const { return m_enter; }
    void setBackspace(Backspace backspace) { m_backspace = backspace; }
    Backspace backspace() const { return m_backspace; }
    void setImplicitCr(bool on) { m_implicitCr = on; }
    bool implicitCr() const { return m_implicitCr; }

    static constexpr int kMaxHistory = 5000;  // 最多留多少行历史

signals:
    void output(const QByteArray &bytes);  // 要发给设备的(按键、终端自己的应答)
    void changed();                        // 屏幕内容变了，界面重画
    void bell();                           // 设备响铃(\a)
    void sizeChanged(int rows, int cols);  // 行列数变了(SSH 要告诉服务器)

private:
    struct Private;  // libvterm 的东西都在 .cpp 里，头文件不用 include 它
    friend struct Private;

    std::unique_ptr<Private> d;
    int m_rows;
    int m_cols;
    bool m_cursorVisible = true;
    CursorShape m_cursorShape = CursorShape::Block;
    bool m_cursorBlink = true;
    bool m_altScreen = false;
    int m_mouseMode = 0;
    bool m_mouseTrackingMove = false;
    bool m_focusReporting = false;
    bool m_implicitCr = false;
    bool m_lastWasCr = false;
    QList<QList<Cell>> m_history;  // 滚出屏幕的行，最旧的在前
    Enter m_enter = Enter::CR;
    Backspace m_backspace = Backspace::Del;
};

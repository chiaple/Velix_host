#pragma once

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QWidget>

class QFrame;
class QMenu;
class QVBoxLayout;
class QLineEdit;
class QPlainTextEdit;
class TerminalScreen;
class TerminalView;
class QTimer;
class CommandStore;
class FileStore;

// 终端：上面是收发记录(设备的文字回复、发出的命令、连接状态)，最下面一行提示行跟正常终端一样直接打字、回车发送。
// 十六进制显示、逐键模式、行尾、发送记录、发送指令 / 文件、清空、终端设置都在右键菜单里。
// 只负责显示和输入，真正发送由主窗口接 sendRequested 信号去做。
//
// 设备正在连续打印时(一段启动信息、一个菜单)，上位机自己的提示(• 和 ⚙ 流程日志)先攒着，
// 等设备停了 quietMs(默认 150 ms)再一起显示，不插在设备那段输出的中间。时间戳还是实际发生的时间。
// 上位机要发东西时(手动发送、流程发送)先把攒着的显示出来，保证"发送"排在设备的回复前面
//
// 主窗口里有一个不显示的 ConsolePanel 当"本体"，负责记录(攒提示、时间戳都在它这里做)。
// 工作台上的「命令行」控件(ConsoleTile)里也是一个 ConsolePanel，调用 followConsole 变成"镜子"：
// 照着本体显示一模一样的内容，在它上面发的东西交给本体发出去，清空、改设置也是对本体做
//
// 右键「终端设置…」打开设置，两个时间都能改(不同设备打印快慢不一样)，存进布局文件：
//   quietMs      上面说的"设备停了多久算打完"，0 = 不攒，提示马上显示
//   idleFlushMs  没换行的文字停了多久先显示(StreamDecoder 用的)，0 = 一直等换行。
//                解析器不归命令行管，这里只负责设置和保存，改了发 idleFlushMsChanged，主窗口转给解析器
class ConsolePanel : public QWidget
{
    Q_OBJECT

public:
    explicit ConsolePanel(QWidget *parent = nullptr);

    void appendReceived(const QString &line);  // ← 设备发来的一整行
    // ← 设备发来的文字，可能是半截：lineEnded 为 false 时这一行先不结束，下一段接在后面
    void appendReceivedText(const QString &text, bool lineEnded);
    // ← 收到的原始字节(HEX 模式下显示成 "AA 55 01"；文字模式下不管，文字由 appendReceivedText 显示)
    void appendReceivedBytes(const QByteArray &data);
    void appendSent(const QString &line);      // → 发给设备的
    void appendInfo(const QString &line);      // • 上位机自己的提示
    // ⚙ 自动化流程的运行日志。level："success" 绿、"error" 红、"warning" 橙，空 = 默认的自动化日志颜色
    void appendAutomation(const QString &line, const QString &level = QString());

    // 把攒着的提示马上显示出来。流程往设备发东西之前调用，让日志的先后顺序跟实际一致
    void flushPending();

    // 每行前面的时间：带毫秒(默认)、只到秒、不显示。侧边栏窄，不需要毫秒时可以省点地方
    enum class TimeFormat { Milliseconds, Seconds, None };
    void setTimeFormat(TimeFormat format) { m_timeFormat = format; }
    TimeFormat timeFormat() const { return m_timeFormat; }

    static constexpr int kDefaultQuietMs = 150;  // 设备停了这么久，就算这一段打完了
    void setQuietMs(int ms);
    int quietMs() const { return m_quietMs; }
    void setIdleFlushMs(int ms);  // 会发 idleFlushMsChanged
    int idleFlushMs() const { return m_idleFlushMs; }

    // 存进布局文件 / 从布局文件读回来。老布局没有这一项：用默认值
    QJsonObject saveSettings() const;
    void loadSettings(const QJsonObject &json);

    // 变成 source 的镜子(见上面的说明)。镜子上的 ⚙ 改的是本体的设置
    void followConsole(ConsolePanel *source);

    // 提示行回车发送时加的行尾(每个终端控件各自存进布局)
    QByteArray lineEnding() const { return m_lineEnding; }
    void setLineEnding(const QByteArray &ending);

    // 发一行(转义、加行尾)并记进发送记录；发送记录在本体里，所有终端共用
    void sendLine(const QString &text, const QByteArray &lineEnding);
    // 串口助手用：直接发字节，shown 是终端里显示成什么(十六进制写成 "AA 55 01")
    void sendBytes(const QByteArray &data, const QString &shown);
    // 串口助手的定时发送：不弹「流程运行期间手动发送」确认；没连接时 ok 置 false，定时发送停下
    bool sendTimed(const QByteArray &data, const QString &shown);
    // 主窗口每往设备写一次就调，给串口助手的发送字节计数
    void countSent(qsizetype bytes) { emit sentBytesCounted(bytes); }
    QStringList history() const;
    void clearHistory();
    void fillHistoryMenu(QMenu *menu);  // 发送记录菜单：点一条用这个终端的行尾再发一次
    void requestSendFile(const QString &fileId);
    void requestSendCommand(const QString &commandId);
    void requestAddFile();
    const FileStore *fileStore() const { return m_files; }
    const CommandStore *commandStore() const { return m_commands; }

    void clearLog();  // 清空记录(镜子也跟着清)

    // ---- 终端模式 ----
    // 打开后收发记录换成终端(TerminalView)：设备发来的原始字节喂给终端，按键直接发给设备，
    // 能用设备的命令行 shell(Tab 补全、方向键翻历史、Ctrl+C、颜色)。镜子跟着侧边栏这个一起切
    bool terminalMode() const { return m_terminalMode; }
    void setTerminalMode(bool on);
    void feedTerminal(const QByteArray &data);
    // 让看得见的终端拿到键盘焦点(连接成功后调：不然焦点还在「连接」按钮上，打的字发不到终端)
    void focusTerminal();  // 设备发来的原始字节(终端模式时主窗口调)
    TerminalScreen *terminalScreen() const { return m_terminal; }

    // ---- HEX 显示 ----
    // 打开后收到的字节全部按十六进制显示(包括二进制波形帧)，文字不再另外显示；关掉回到文字。镜子跟着一起切
    bool hexMode() const { return m_hexMode; }
    void setHexMode(bool on);
    // 命令行每秒最多显示多少行收到的东西。数据很快(每秒几千行)时多的不显示，每秒补一行提示，
    // 不然文字框一直插行会把整个界面拖慢。数据本身照常收、照常画波形
    static constexpr int kMaxReceivedLinesPerSecond = 500;
    static constexpr int kHexBytesPerLine = 32;  // HEX 一行最多几个字节，一批来得多就折成几行
    static constexpr int kMaxHistory = 50;       // 发送过的命令最多记多少条

    // 「文件」按钮的菜单列出文件区里的文件
    void setFileStore(const FileStore *files) { m_files = files; }
    // 「指令」按钮的菜单列出指令台里的指令
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }

signals:
    void sendRequested(const QByteArray &data);
    void manualSendRequested(const QByteArray &data, const QString &shown);  // 串口助手发的，主窗口按手动发送处理
    void timedSendRequested(const QByteArray &data, const QString &shown, bool *ok);  // 同线程直接连接
    // 给串口助手的原始数据(只有本体发)：收到的文字(已滤掉波形帧)、收到的原始字节、发出去的(显示文字)、发了几个字节
    void receivedTextShown(const QString &text, bool lineEnded);
    void receivedBytesShown(const QByteArray &data);
    void sentShown(const QString &line);
    void automationShown(const QString &line, const QString &level);
    void sentBytesCounted(qsizetype bytes);
    void sendFileRequested(const QString &fileId);  // 从「文件」菜单里选了一个
    void sendCommandRequested(const QString &commandId);  // 从「指令」菜单里选了一条
    void addFileRequested();                       // 菜单里点了「添加文件…」
    void idleFlushMsChanged(int ms);
    void terminalInput(const QByteArray &data);  // 终端里按的键(翻好的字节)，直接发给设备
    void terminalModeChanged(bool on);
    void hexModeChanged(bool on);
    void terminalFocusRequested();
    // 记日志用(「设置」→「日志」的收发记录)：一整行完整的记录。marker 是 ←(收到)、→(发出)、⚙(自动化)、•(提示)。
    // 收到的文字拼成整行才发，不受「每秒最多显示 500 行」限制，显示不过来的行也记；只有本体发，镜子不发
    void logLine(const QString &marker, const QString &text);
    void terminalNotice(const QString &text);  // 终端模式下的提示，发给镜子：各自在终端底部浮出来  // focusTerminal 发给镜子：哪个看得见哪个拿焦点

    // 给镜子用：写了一整行(结构化参数，免去重复拼装和解析 HTML)、往最后一行后面接了文字、清空了
    void lineWritten(const QString &time, const QString &marker, const QColor &markerColor,
                     const QString &text, const QColor &textColor);
    void textAppended(const QString &text);
    void logCleared();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;  // 输入框里 ↑ / ↓ 翻历史

private:
    void noticeInTerminal(const QString &text);  // 终端模式下：记录藏起来了，提示改成在终端底部浮出来
    void send();
    void sendText(const QString &text);  // 发一条(转义、加行尾)，记进历史
    void addHistory(const QString &text);
    void showHistoryMenu();              // 输入框右边小时钟点开的菜单
    void showContextMenu(const QPoint &globalPos);  // 右键菜单(收发记录和逐键模式的终端屏幕上一样)
    ConsolePanel *owner();               // 历史记录在本体里：镜子返回本体，本体返回自己
    void openSettings(QWidget *anchor = nullptr);  // 「终端设置…」窗口。anchor：在哪个控件上弹出来(镜子传自己)
    void appendToLastLine(const QString &text);
    QString timeText() const;  // 现在的时间，按设置的格式；不显示时是空的
    // 上位机自己的一行：设备正在打印就先攒着，否则马上显示
    // textColor：这一行文字的颜色，无效色就是普通文字色(设备发来的、发出去的)；自动化日志整行换个颜色好区分
    void appendLine(const QString &marker, const QColor &markerColor, const QString &text,
                    const QColor &textColor = QColor());
    void writeLine(const QString &time, const QString &marker, const QColor &markerColor, const QString &text,
                   const QColor &textColor = QColor());
    void insertLine(const QString &time, const QString &marker, const QColor &markerColor, const QString &text,
                    const QColor &textColor);
    bool allowReceivedLine();  // 这一秒还能不能再显示一行收到的(超过上限就记一笔"没显示")
    void reportDropped();      // 每秒一次：上一秒有没显示的，补一行提示

    QPlainTextEdit *m_log;
    // 写进命令行的那几种颜色(时间、箭头、日志、提示……)当时是什么：主题变了，按它把已有的行换成新颜色
    QHash<QString, QRgb> m_logColors;
    static QHash<QString, QRgb> currentLogColors();
    void recolorLog();
    QLineEdit *m_input;
    QWidget *m_promptRow = nullptr;  // 提示行：› + 输入框
    QFrame *m_box = nullptr;         // 收发记录和提示行的框，逐键模式时整个藏起来
    QByteArray m_lineEnding = "\r\n";
    bool m_lineOpen = false;  // 最后一行是设备的半截文字，还没换行
    QString m_logPartial;     // 记日志用：设备还没换行的半截文字，换行了(或者中间插进别的记录)再整行发 logLine
    void logReceived(const QString &text, bool lineEnded);
    void logOther(const QString &marker, const QString &text);
    const FileStore *m_files = nullptr;
    const CommandStore *m_commands = nullptr;
    ConsolePanel *m_source = nullptr;  // 是镜子的话，照着哪个显示

    // 终端模式
    TerminalScreen *m_terminal;        // 侧边栏这个自己的；镜子显示的是侧边栏那个的
    TerminalView *m_terminalView;
    QStringList m_history;                // 发送过的命令，最新的在最前面(只有本体的有用)
    int m_historyIndex = -1;              // ↑ / ↓ 翻到第几条，-1 = 没在翻
    bool m_hexMode = false;
    // 显示限速：这一秒显示了几行、有几行没显示
    int m_shownThisSecond = 0;
    int m_droppedThisSecond = 0;
    QTimer *m_rateTimer = nullptr;
    QVBoxLayout *m_mainLayout = nullptr;
    bool m_terminalMode = false;

    // 攒着还没显示的一行
    struct PendingLine
    {
        QString time;
        QString marker;
        QColor color;
        QString text;
        QColor textColor;
    };
    QList<PendingLine> m_pending;
    QTimer *m_quietTimer;  // 设备每来一段就重新计时，到点说明设备停了
    int m_quietMs = kDefaultQuietMs;
    int m_idleFlushMs;  // 构造时取 StreamDecoder 的默认值
    TimeFormat m_timeFormat = TimeFormat::Milliseconds;
};

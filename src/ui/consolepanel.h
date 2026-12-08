#pragma once

#include <QColor>
#include <QJsonObject>
#include <QWidget>

class QFrame;
class QMenu;
class QVBoxLayout;
class TerminalScreen;
class TerminalView;
class CommandStore;
class FileStore;

// 终端：整块就是一块与真实终端一致的 VT100 / xterm-256color 屏幕(TerminalView)，无独立输入框。
// 按键直接实时发送给设备，屏幕直接解析并渲染设备的 ANSI 控制序列与回显；
// 复制、粘贴、全选、发送指令 / 文件、清屏、终端设置均在右键菜单里。
// 只负责显示和键盘鼠标交互，真正发送由主窗口接 terminalInput / sendRequested 等信号去做。
//
// 主窗口里有一个不显示的 ConsolePanel 当"本体"，统一维护终端屏幕(TerminalScreen)、日志与指令历史、转发给串口助手 / 事件流；
// 工作台上的「终端」控件(ConsoleTile)里也是一个 ConsolePanel，调用 followConsole 变成"镜子"：
// 多个终端控件共享同一块 TerminalScreen，清空、改设置也是对本体做。
class ConsolePanel : public QWidget
{
    Q_OBJECT

public:
    explicit ConsolePanel(QWidget *parent = nullptr);

    void appendReceived(const QString &line);  // ← 设备发来的一整行
    void appendReceivedText(const QString &text, bool lineEnded);
    void appendReceivedBytes(const QByteArray &data);
    void appendSent(const QString &line);      // → 发给设备的
    void appendInfo(const QString &line);      // • 上位机自己的提示
    void appendAutomation(const QString &line, const QString &level = QString());

    void flushPending() {}

    // 兼容接口：保留配置读写与智能体工具兼容性；终端本体始终直接实时显示终端屏幕
    enum class TimeFormat { Milliseconds, Seconds, None };
    void setTimeFormat(TimeFormat format) { m_timeFormat = format; }
    TimeFormat timeFormat() const { return m_timeFormat; }

    static constexpr int kDefaultQuietMs = 150;
    void setQuietMs(int ms);
    int quietMs() const { return m_quietMs; }
    void setIdleFlushMs(int ms);  // 会发 idleFlushMsChanged
    int idleFlushMs() const { return m_idleFlushMs; }

    // 存进布局文件 / 从布局文件读回来。老布局没有这一项：用默认值
    QJsonObject saveSettings() const;
    void loadSettings(const QJsonObject &json);

    // 变成 source 的镜子(见上面的说明)。镜子上的右键设置改的是本体的设置
    void followConsole(ConsolePanel *source);

    QByteArray lineEnding() const { return m_lineEnding; }
    void setLineEnding(const QByteArray &ending);

    // 串口助手 / 指令工具接口：发送历史在本体里共用
    void sendLine(const QString &text, const QByteArray &lineEnding);
    void sendBytes(const QByteArray &data, const QString &shown);
    bool sendTimed(const QByteArray &data, const QString &shown);
    void countSent(qsizetype bytes) { emit sentBytesCounted(bytes); }
    QStringList history() const;
    void clearHistory();
    void fillHistoryMenu(QMenu *menu);
    void requestSendFile(const QString &fileId);
    void requestSendCommand(const QString &commandId);
    void requestAddFile();
    const FileStore *fileStore() const { return m_files; }
    const CommandStore *commandStore() const { return m_commands; }

    void clearLog();  // 清屏并重置终端屏幕(所有镜子同步清空)

    bool terminalMode() const { return true; }
    void setTerminalMode(bool on);  // 始终为真实终端，保留兼容接口
    void feedTerminal(const QByteArray &data);
    void showTerminalNotice(const QString &text);
    void focusTerminal();
    TerminalScreen *terminalScreen() const { return m_terminal; }
    TerminalView *terminalView() const { return m_terminalView; }

    bool hexMode() const { return m_hexMode; }
    void setHexMode(bool on);
    static constexpr int kMaxHistory = 50;

    void setFileStore(const FileStore *files) { m_files = files; }
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }

signals:
    void sendRequested(const QByteArray &data);
    void manualSendRequested(const QByteArray &data, const QString &shown);
    void timedSendRequested(const QByteArray &data, const QString &shown, bool *ok);
    // 给串口助手的原始数据(只有本体发)：收到的文字(已滤掉波形帧)、收到的原始字节、发出去的(显示文字)、发了几个字节
    void receivedTextShown(const QString &text, bool lineEnded);
    void receivedBytesShown(const QByteArray &data);
    void sentShown(const QString &line);
    void automationShown(const QString &line, const QString &level);
    void sentBytesCounted(qsizetype bytes);
    void sendFileRequested(const QString &fileId);
    void sendCommandRequested(const QString &commandId);
    void addFileRequested();
    void idleFlushMsChanged(int ms);
    void terminalInput(const QByteArray &data);  // 终端里按的键(翻好的字节)，直接发给设备
    void terminalModeChanged(bool on);
    void hexModeChanged(bool on);
    void terminalFocusRequested();
    // 记日志用(「设置」→「日志」的收发记录 / 事件流)：一整行完整的记录
    void logLine(const QString &marker, const QString &text);
    void terminalNotice(const QString &text);
    void logCleared();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void noticeInTerminal(const QString &text);
    void bindTerminalView(TerminalView *view);
    void updateFocusFrame(bool focused);
    void sendText(const QString &text);
    void addHistory(const QString &text);
    void showContextMenu(const QPoint &globalPos);
    ConsolePanel *owner();
    void openSettings(QWidget *anchor = nullptr);
    void logReceived(const QString &text, bool lineEnded);
    void logOther(const QString &marker, const QString &text);

    QFrame *m_box = nullptr;
    QVBoxLayout *m_boxLayout = nullptr;
    QByteArray m_lineEnding = "\r\n";
    QString m_logPartial;
    const FileStore *m_files = nullptr;
    const CommandStore *m_commands = nullptr;
    ConsolePanel *m_source = nullptr;

    TerminalScreen *m_terminal = nullptr;
    TerminalView *m_terminalView = nullptr;
    QStringList m_history;
    bool m_hexMode = false;
    bool m_terminalMode = true;
    int m_quietMs = kDefaultQuietMs;
    int m_idleFlushMs;
    TimeFormat m_timeFormat = TimeFormat::Milliseconds;
};

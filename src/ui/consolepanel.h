#pragma once

#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QTimer;
class CommandStore;
class FileStore;

// 命令行(侧边栏的「命令行」标签)：上面是收发记录(设备的文字回复、发出的命令、连接状态)，
// 下面输入命令发给设备。侧边栏是竖长条，所以输入框单独一行，行尾、⚙ 设置、指令、文件、清空、发送放在它下面。
// 只负责显示和输入，真正发送由主窗口接 sendRequested 信号去做。
//
// 设备正在连续打印时(一段启动信息、一个菜单)，上位机自己的提示(• 和 ⚙ 流程日志)先攒着，
// 等设备停了 quietMs(默认 150 ms)再一起显示，不插在设备那段输出的中间。时间戳还是实际发生的时间。
// 上位机要发东西时(手动发送、流程发送)先把攒着的显示出来，保证"发送"排在设备的回复前面
//
// 「⚙」按钮打开命令行设置，两个时间都能改(不同设备打印快慢不一样)，存进布局文件：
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
    void appendSent(const QString &line);      // → 发给设备的
    void appendInfo(const QString &line);      // • 上位机自己的提示
    void appendAutomation(const QString &line);  // ⚙ 自动化流程的运行日志

    // 把攒着的提示马上显示出来。流程往设备发东西之前调用，让日志的先后顺序跟实际一致
    void flushPending();

    static constexpr int kDefaultQuietMs = 150;  // 设备停了这么久，就算这一段打完了
    void setQuietMs(int ms);
    int quietMs() const { return m_quietMs; }
    void setIdleFlushMs(int ms);  // 会发 idleFlushMsChanged
    int idleFlushMs() const { return m_idleFlushMs; }

    // 存进布局文件 / 从布局文件读回来。老布局没有这一项：用默认值
    QJsonObject saveSettings() const;
    void loadSettings(const QJsonObject &json);

    // 「文件」按钮的菜单列出文件区里的文件
    void setFileStore(const FileStore *files) { m_files = files; }
    // 「指令」按钮的菜单列出指令台里的指令
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }

signals:
    void sendRequested(const QByteArray &data);
    void sendFileRequested(const QString &fileId);  // 从「文件」菜单里选了一个
    void sendCommandRequested(const QString &commandId);  // 从「指令」菜单里选了一条
    void addFileRequested();                       // 菜单里点了「添加文件…」
    void idleFlushMsChanged(int ms);

private:
    void send();
    void openSettings();  // 「⚙」：两个时间的设置窗口
    // 上位机自己的一行：设备正在打印就先攒着，否则马上显示
    void appendLine(const QString &marker, const QString &markerColor, const QString &text);
    void writeLine(const QString &time, const QString &marker, const QString &markerColor, const QString &text);

    QPlainTextEdit *m_log;
    QLineEdit *m_input;
    QComboBox *m_lineEnding;
    bool m_lineOpen = false;  // 最后一行是设备的半截文字，还没换行
    const FileStore *m_files = nullptr;
    const CommandStore *m_commands = nullptr;

    // 攒着还没显示的一行
    struct PendingLine
    {
        QString time;
        QString marker;
        QString color;
        QString text;
    };
    QList<PendingLine> m_pending;
    QTimer *m_quietTimer;  // 设备每来一段就重新计时，到点说明设备停了
    int m_quietMs = kDefaultQuietMs;
    int m_idleFlushMs;  // 构造时取 StreamDecoder 的默认值
};

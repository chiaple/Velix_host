#pragma once

#include <QWidget>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class FileStore;

// 命令行(侧边栏的「命令行」标签)：上面是收发记录(设备的文字回复、发出的命令、连接状态)，
// 下面输入命令发给设备。侧边栏是竖长条，所以输入框单独一行，行尾、清空、发送放在它下面。
// 只负责显示和输入，真正发送由主窗口接 sendRequested 信号去做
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

    // 「文件」按钮的菜单列出文件区里的文件
    void setFileStore(const FileStore *files) { m_files = files; }

signals:
    void sendRequested(const QByteArray &data);
    void sendFileRequested(const QString &fileId);  // 从「文件」菜单里选了一个
    void addFileRequested();                       // 菜单里点了「添加文件…」

private:
    void send();
    void appendLine(const QString &marker, const QString &markerColor, const QString &text);

    QPlainTextEdit *m_log;
    QLineEdit *m_input;
    QComboBox *m_lineEnding;
    bool m_lineOpen = false;  // 最后一行是设备的半截文字，还没换行
    const FileStore *m_files = nullptr;
};

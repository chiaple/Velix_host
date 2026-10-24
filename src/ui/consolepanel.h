#pragma once

#include <QWidget>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;

// 命令行(侧边栏的「命令行」标签)：上面是收发记录(设备的文字回复、发出的命令、连接状态)，
// 下面输入命令发给设备。侧边栏是竖长条，所以输入框单独一行，行尾、清空、发送放在它下面。
// 只负责显示和输入，真正发送由主窗口接 sendRequested 信号去做
class ConsolePanel : public QWidget
{
    Q_OBJECT

public:
    explicit ConsolePanel(QWidget *parent = nullptr);

    void appendReceived(const QString &line);  // ← 设备发来的
    void appendSent(const QString &line);      // → 发给设备的
    void appendInfo(const QString &line);      // • 上位机自己的提示
    void appendAutomation(const QString &line);  // ⚙ 自动化流程的运行日志

signals:
    void sendRequested(const QByteArray &data);

private:
    void send();
    void appendLine(const QString &marker, const QString &markerColor, const QString &text);

    QPlainTextEdit *m_log;
    QLineEdit *m_input;
    QComboBox *m_lineEnding;
};

#pragma once

#include <QElapsedTimer>
#include <QStringList>

#include "ui/tile.h"

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class QAction;
class QTimer;
class ConsolePanel;

// 串口助手：上面收发记录，下面输入框 + 行尾，再下面一排按钮(⚙、HEX、指令、文件、清空、发送)，
// 跟终端没拆开之前的样子一样，但跟终端互不相干：HEX 显示等只管这个控件。
//   ⚙ 里：时间戳、十六进制发送、定时发送(和间隔)、收发字节计数和复位
// 数据从主窗口里的终端本体(ConsolePanel)拿：它把收到的文字、原始字节、发出去的内容都转发一份过来；
// 发送也交给它，主窗口按手动发送处理(遵守「流程运行期间手动发送」)，发出去的照样记在终端里
class SerialAssistantTile : public Tile
{
    Q_OBJECT

public:
    SerialAssistantTile(const QString &title, ConsolePanel *console, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("serial"); }
    QSize defaultGridSize() const override { return {120, 80}; }
    QSize minimumGridSize() const override { return {80, 40}; }

    static constexpr int kMaxHistory = 50;
    static constexpr int kMaxBlocks = 5000;  // 接收区最多留几行

signals:
    // 收发记录右键「计算校验」：选中的内容交给校验计算器(十六进制还是文本由校验计算器判断)
    void checksumDataRequested(const QString &text);

protected:
    // 名称放在收发记录右上角(跟终端控件一样)，按住名称拖动控件
    QPoint titlePosition(const QSize &titleSize) const override;
    void resizeEvent(QResizeEvent *event) override;
    // {"hexView": false, "timestamp": false, "hexSend": false, "lineEnding": "\r\n",
    //  "timerMs": 1000, "input": "...", "history": [...]}；老的「发送」控件只有 lineEnding
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    bool eventFilter(QObject *watched, QEvent *event) override;  // 输入框里 ↑ / ↓ 翻发送记录

private:
    // 要显示的一段：收到的、发出去的、自动化日志、提示
    enum class Kind { Received, Sent, Automation, Info };
    void queue(Kind kind, const QString &text, bool lineEnded, const QString &level = QString());
    void flush();  // 攒了一会儿(30 ms)一起写进文字框，数据很快时不至于每来一段就重排一次
    void onReceivedText(const QString &text, bool lineEnded);
    void onReceivedBytes(const QByteArray &data);
    void onSent(const QString &line);
    void onAutomation(const QString &line, const QString &level);
    bool buildData(const QString &text, QByteArray *data, QString *shown, QString *error) const;
    void sendText(const QString &text);
    void send();
    void sendTimed();
    void setTimerOn(bool on);
    void addHistory(const QString &text);
    void showHistoryMenu();
    void updateCounters();
    void updateSendMode();
    void arrange();  // 窄的时候 HEX、指令、文件挪到第二行
    void fillSettingsMenu(QMenu *menu);
    void showViewMenu(const QPoint &pos);

    ConsolePanel *m_console;
    QPlainTextEdit *m_view;
    QPushButton *m_hexView;
    QAction *m_timestamp;
    QAction *m_showAutomation;
    QLineEdit *m_input;
    QAction *m_hexSend;
    QComboBox *m_lineEnding;
    QAction *m_timerOn;
    int m_timerMs = 1000;
    QTimer *m_sendTimer;
    QTimer *m_flushTimer;
    QToolButton *m_settingsButton;
    QPushButton *m_commandButton;
    QPushButton *m_fileButton;
    QPushButton *m_clearButton;
    QPushButton *m_sendButton;
    class QHBoxLayout *m_buttonRow;
    class QHBoxLayout *m_extraRow;
    bool m_twoRows = false;

    struct Piece
    {
        Kind kind;
        QString text;
        bool lineEnded;
        QString level;
    };
    QList<Piece> m_pending;
    bool m_atLineStart = true;  // 文字框最后一行是空的(下一段要先写时间戳)
    qint64 m_rxBytes = 0;
    qint64 m_txBytes = 0;
    QStringList m_history;
    int m_historyIndex = -1;
    int m_wheelDelta = 0;
    QString m_draft;
};

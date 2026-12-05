#pragma once

#include "ui/tile.h"

class QComboBox;
class QHBoxLayout;
class QLineEdit;
class QPushButton;
class ConsolePanel;

// 发送控件：输入一行发给设备(可写转义字符，选行尾)，旁边是「指令」「文件」菜单和「发送」按钮。
// 跟终端分开放：终端只管看回复和直接打字，这里管拼好命令、发指令台的指令、发文件区的文件。
// 发送和发送记录都交给主窗口里的终端本体(ConsolePanel)：发出去的照样显示在终端里，记录所有终端、发送控件共用
class SendTile : public Tile
{
    Q_OBJECT

public:
    SendTile(const QString &title, ConsolePanel *console, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("send"); }
    QSize defaultGridSize() const override { return {120, 18}; }
    QSize minimumGridSize() const override { return {50, 12}; }

    // 布局升级时用：老布局里终端控件存的行尾
    void setLineEnding(const QByteArray &ending);

protected:
    ChromeMode defaultTitleMode() const override { return ChromeMode::Never; }
    // {"lineEnding": "\r\n"}
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;  // 输入框里 ↑ / ↓ 翻发送记录

private:
    void send();
    void arrange();  // 宽的时候一行，窄的时候按钮挪到第二行

    ConsolePanel *m_console;
    QLineEdit *m_input;
    QComboBox *m_lineEnding;
    QPushButton *m_commandButton;
    QPushButton *m_fileButton;
    QPushButton *m_sendButton;
    QHBoxLayout *m_firstRow;
    QHBoxLayout *m_secondRow;
    bool m_twoRows = false;
    int m_historyIndex = -1;  // ↑ / ↓ 翻到第几条，-1 = 没在翻
};

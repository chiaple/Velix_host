#pragma once

#include "ui/tile.h"

class ConsolePanel;

// 终端控件：把真实终端放到工作台上，想放多大放多大，无独立输入框，直接在屏幕内输入、Ctrl+C、Tab 补全。
// 里面是一个 ConsolePanel 的"镜子"(见 ConsolePanel::followConsole)：照着主窗口里那个不显示的终端"本体"
// 同步显示同一块 VT100/xterm 终端屏幕，右键可复制粘贴、清屏、发送指令/文件与打开终端设置。
// 多个终端控件同步共享同一屏幕；传统串口助手(接收区 + 发送区)是另一个控件 SerialAssistantTile
class ConsoleTile : public Tile
{
    Q_OBJECT

public:
    ConsoleTile(const QString &title, ConsolePanel *source, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("console"); }
    QSize defaultGridSize() const override { return {120, 80}; }
    QSize minimumGridSize() const override { return {60, 20}; }

protected:
    // 只存行尾：记录本身在本体里，不存
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    // 名字放在文字区右上角：日志从左边开始写，右上角最不挡字；再空出滚动条和 ✕ 的位置
    QPoint titlePosition(const QSize &titleSize) const override;

private:
    ConsolePanel *m_console;
};

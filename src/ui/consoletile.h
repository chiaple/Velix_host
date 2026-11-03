#pragma once

#include "ui/tile.h"

class ConsolePanel;

// 命令行控件：把命令行放到工作台上，想放多大放多大。
// 里面是一个 ConsolePanel 的"镜子"(见 ConsolePanel::followConsole)：照着主窗口里那个不显示的命令行"本体"
// 显示同一份收发记录，在这里输入、发指令、发文件、改设置(⚙)都是对本体操作。
// 命令行只有这一种形式(侧边栏里没有)，几个命令行控件显示的内容一样
class ConsoleTile : public Tile
{
    Q_OBJECT

public:
    ConsoleTile(const QString &title, ConsolePanel *source, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("console"); }
    QSize defaultGridSize() const override { return {120, 80}; }
    QSize minimumGridSize() const override { return {80, 40}; }

protected:
    // 只存行尾：记录本身在本体里，不存
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    // 名字放在文字区右上角：日志从左边开始写，右上角最不挡字；再空出滚动条和 ✕ 的位置
    QPoint titlePosition(const QSize &titleSize) const override;

private:
    ConsolePanel *m_console;
};

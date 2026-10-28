#pragma once

#include "ui/tile.h"

class ConsolePanel;

// 命令行控件：把命令行放到工作台上，想放多大放多大。
// 里面是一个 ConsolePanel 的"镜子"(见 ConsolePanel::followConsole)：
// 跟侧边栏的命令行显示同一份收发记录，在这里输入、发指令、发文件都跟在侧边栏里一样。
// 适合烧录、调试这种主要看文字的场景：页面上放一个大命令行，旁边放几个按钮，侧边栏收起来
class ConsoleTile : public Tile
{
    Q_OBJECT

public:
    ConsoleTile(const QString &title, ConsolePanel *source, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("console"); }
    QSize defaultGridSize() const override { return {120, 80}; }
    QSize minimumGridSize() const override { return {80, 40}; }

protected:
    // 只存行尾：记录本身在侧边栏那份里，不存
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    // 名字放在文字区右上角：日志从左边开始写，右上角最不挡字；再空出滚动条和 ✕ 的位置
    QPoint titlePosition(const QSize &titleSize) const override;

private:
    ConsolePanel *m_console;
};

#pragma once

#include "ui/tile.h"

class ConsolePanel;
class FeedView;

// 事件流：命令行记录的大屏版，一行一条，左边序号、中间一个小标签(rx 收到、tx 发出、auto 自动化、info 提示)、
// 右边内容，最新的在最底下，往上越旧越淡。不能输入，只是看：放在大屏页面上看设备在说什么、流程跑到哪。
// 跟命令行控件看的是同一个本体(ConsolePanel 的 logLine)，放上来之后的记录才有。
// 右键「设置…」选显示哪几类；「清空」只清这个控件
class FeedTile : public Tile
{
    Q_OBJECT

public:
    FeedTile(const QString &title, ConsolePanel *console, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("feed"); }
    QSize defaultGridSize() const override { return {100, 50}; }
    QSize minimumGridSize() const override { return {40, 20}; }

protected:
    void fillContextMenu(QMenu *menu) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    FeedView *m_view;
};

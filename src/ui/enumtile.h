#pragma once

#include "ui/tile.h"

#include <QList>

class ChannelStore;
class QLabel;
class QTimer;

// 枚举显示控件：把某个通道的数值换成文字显示，比如设备用一路通道发状态码，0 = 停机、1 = 运行、2 = 故障。
// 跟 C 里的 enum 一个意思：每个整数对应一个名字。每个值还可以选一种颜色(正常绿、警告橙、危险红……)。
// 通道的值先四舍五入成整数再查表；表里没有的值显示「未定义」。下面小字显示原始数值(可以关掉)。
// 通道和对照表在右键「设置…」里改，每秒刷新 10 次
class EnumTile : public Tile
{
    Q_OBJECT

public:
    EnumTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("enum"); }
    QSize defaultGridSize() const override { return {60, 20}; }
    QSize minimumGridSize() const override { return {40, 15}; }

    // 对照表里的一项
    struct Item
    {
        qint64 value = 0;
        QString text;
        QString color;  // 空 = 普通文字颜色；或者 accent / success / warning / danger(样式表里对应的颜色)
    };

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();

    ChannelStore *m_store;
    int m_channel = 0;
    QList<Item> m_items;
    bool m_showRaw = true;  // 文字下面显示原始数值

    QLabel *m_text;
    QLabel *m_raw;
    QTimer *m_timer = nullptr;
};

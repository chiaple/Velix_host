#pragma once

#include "ui/tile.h"

class ChannelStore;
class ArrayView;

// 阵列图：一组通道按顺序排成 行 × 列 的格子，灰度表示大小(越白越大)。
// 8×8 ToF 测距、触摸矩阵、温度阵列、电池模组每节电芯这类「一次一整张」的数据，设备按通道顺序发就行。
// 右键「把现在的存为参考」：拿一块好板子 / 正常状态存一份，之后左边是参考、右边是实时，
// 跟参考差得多(超过阈值)的格子标成强调色，下面一排柱子是每格的偏差，底下写几格超出。参考存进布局。
// 右键「设置…」：起始通道、行数、列数、量程(默认自动)、阈值
class ArrayTile : public Tile
{
    Q_OBJECT

public:
    ArrayTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("array"); }
    QSize defaultGridSize() const override { return {120, 60}; }
    QSize minimumGridSize() const override { return {40, 24}; }

protected:
    void fillContextMenu(QMenu *menu) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    ChannelStore *m_store;
    ArrayView *m_view;
};

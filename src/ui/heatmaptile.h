#pragma once

#include "ui/tile.h"

class ChannelStore;
class TimeWindow;
class HeatmapView;

// 热力图：每个通道一行，横着把波形显示的那一段分成几十个正方形格子，每格按平均值分档上色
// (小的是深浅几种灰，大的是强调色，最大的接近白)。
// 一眼看出哪几路在什么时候变大、几路之间谁跟着谁，通道多(十几二十路)时比叠在一张波形图上清楚。
// 每行默认按自己的最小 / 最大上色；勾「所有行用同一个量程」时几路之间也能比大小。
// 左边写通道名，右边写最新值(偏高时用强调色)。格数默认自动：按宽度放得下几个正方形就分几格。右键「设置…」选通道(不勾 = 全部)、格数、量程方式
class HeatmapTile : public Tile
{
    Q_OBJECT

public:
    HeatmapTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("heatmap"); }
    QSize defaultGridSize() const override { return {100, 50}; }
    QSize minimumGridSize() const override { return {40, 20}; }

protected:
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    ChannelStore *m_store;
    HeatmapView *m_view;
};

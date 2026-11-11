#pragma once

#include "ui/tile.h"

class ChannelStore;
class ParticleView;

// 粒子流：几千个带拖尾的光点顺着一个矢量流动，像大屏上的流场。
// 选两个通道当矢量 (X, Y)：方向就是粒子流的方向，大小决定流多快、多亮(电流矢量、风向风速、姿态的横滚 / 俯仰都行)；
// 只选 X 时往右流，速度跟着 X 的大小。量程自动：按最近见过的最大值，慢慢回落。
// 加一点湍流让流线弯曲，没数据时粒子慢慢飘着。右上角小罗盘写方向和大小。
// 右键「设置…」选通道、粒子数量、拖尾长短、湍流
class ParticleTile : public Tile
{
    Q_OBJECT

public:
    ParticleTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("particles"); }
    QSize defaultGridSize() const override { return {100, 60}; }
    QSize minimumGridSize() const override { return {40, 24}; }

protected:
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    ChannelStore *m_store;
    ParticleView *m_view;
};

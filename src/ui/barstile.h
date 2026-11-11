#pragma once

#include "ui/tile.h"

class ChannelStore;
class TimeWindow;
class BarsView;

// 柱状图：几个通道并排成柱子，实时上下跳，适合多路 ADC、几节电池、各相电流这种「横着比大小」的。
// 柱子默认是一格一格的(像大屏上的电平表)，顶上一格亮一点；上面写数值，下面写通道名，颜色跟通道一样。
// 量程默认自动：按现在波形显示的那一段里这些通道的最大 / 最小(包含 0)，变大马上跟、变小慢慢收；也可以手填。
// 右键「设置…」选通道(不勾 = 全部)、量程、小数位数、是否分格
class BarsTile : public Tile
{
    Q_OBJECT

public:
    BarsTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("bars"); }
    QSize defaultGridSize() const override { return {80, 50}; }
    QSize minimumGridSize() const override { return {30, 24}; }

protected:
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    ChannelStore *m_store;
    BarsView *m_view;
};

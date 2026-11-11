#pragma once

#include <QElapsedTimer>
#include <QWidget>

#include "analysis/threephase.h"
#include "ui/tile.h"

class ChannelStore;
class FrameRateMeter;
class TimeWindow;

// 光环：三相电流一眼看出平不平衡。
//   外圈三段  A / B / C 相各一段(通道颜色)，越亮越粗 = 这一相有效值越大；超过警戒值变红、一闪一闪
//   外圈光束  每相一束往外射，长短跟着这一相的瞬时值
//   中间      三相合成的电流矢量(Clarke 变换)，一根光束跟着转，后面拖一段余辉：
//             三相平衡是正圆，哪一相大了小了是椭圆，缺相是一条线
//   角落      右上各相有效值，左下不平衡度、频率和相序
// 看的是跟波形同一个时间窗口的最新一段：暂停、往回翻时光环也停在那一刻；数据停了慢慢暗下去
class HaloView : public QWidget
{
    Q_OBJECT

public:
    HaloView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent = nullptr);

    int channels[3] = {0, 1, 2};
    int windowFrames = 200;   // 算有效值、画余辉用最近多少帧
    double fullScale = 0.0;   // 满量程(峰值)，0 = 自动
    double warnRms = 0.0;     // 有效值超过它报警，0 = 不报

    ThreePhase::Result analyze() const;  // 按现在的设置算一遍(测试也用)
    double sampleRate() const;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_meter;
    double m_autoScale = 0.0;      // 自动量程：往最近的峰值慢慢靠，不一跳一跳
    qint64 m_lastTotal = -1;       // 上次画的时候一共多少帧：没新数据时慢慢变暗
    QElapsedTimer m_staleClock;
    QElapsedTimer m_clock;         // 报警闪烁用
};

class HaloTile : public Tile
{
    Q_OBJECT

public:
    HaloTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
             QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("halo"); }
    QSize defaultGridSize() const override { return {80, 70}; }
    QSize minimumGridSize() const override { return {44, 40}; }
    HaloView *view() const { return m_view; }
    void channelRemoved(int index) override;
    void channelInserted(int index) override;

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void guessChannels();  // 还没设置过：按名字找 A相 / Ia 这种，找不到用前三个通道

    ChannelStore *m_store;
    HaloView *m_view;
    bool m_configured = false;
};

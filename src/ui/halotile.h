#pragma once

#include <QElapsedTimer>
#include <QWidget>

#include <vector>

#include "analysis/threephase.h"
#include "ui/tile.h"

class ChannelStore;
class FrameRateMeter;
class TimeWindow;

// 光环：三相电流一眼看出平不平衡，做成科幻大屏的样子，但画的每样东西都是真数据：
//   环带      A / B / C 三段，每段几块小面板：这一相的波形、有效值 / 峰值、幅值分布、电平格子、
//             按采样画的「代码行」。矢量转到哪，哪几块亮
//   光束      每相从环外射出一束光丝，长短亮暗跟这一相的瞬时值；光丝每隔一会儿换一批(节拍忽快忽慢)
//   环里      三相合成的电流矢量(Clarke 变换)和余辉：平衡是正圆，不平衡是椭圆，缺相是一条线；
//             后面一层粒子跟着矢量的方向漂
//   底下      各相有效值、不平衡度、频率和相序，下面的细条是占满量程的多少
// 50 Hz 的矢量一秒转 50 圈，直接画只看得到一团乱闪。默认「慢放」：像频闪灯一样，
// 每次从最近一圈里挑一个角度慢慢往前走的点来画，看到的是同样形状、放慢了的旋转，光束按相序一个接一个亮。
// 看的是跟波形同一个时间窗口的最新一段：暂停、往回翻时光环也停在那一刻；数据停了慢慢暗下去。
// 双击全屏，再双击或按 Esc 退出
class HaloView : public QWidget
{
    Q_OBJECT

public:
    HaloView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent = nullptr);

    int channels[3] = {0, 1, 2};
    int windowFrames = 200;   // 算有效值、画余辉用最近多少帧
    double fullScale = 0.0;   // 满量程(峰值)，0 = 自动
    double warnRms = 0.0;     // 有效值超过它报警，0 = 不报
    bool slowMotion = true;   // 慢放(频闪)：矢量、光束按慢下来的转速画

    void copySettings(const HaloView *other);
    ThreePhase::Result analyze() const;  // 按现在的设置算一遍(测试也用)
    double sampleRate() const;

signals:
    void fullScreenRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool collect(std::vector<float> samples[3]) const;  // 三相最近 windowFrames 帧；通道不存在返回 false

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_meter;
    double m_autoScale = 0.0;      // 自动量程：往最近的峰值慢慢靠，不一跳一跳
    qint64 m_lastTotal = -1;       // 上次画的时候一共多少帧：没新数据时慢慢变暗
    QElapsedTimer m_staleClock;
    QElapsedTimer m_clock;         // 节拍、慢放、报警闪烁用
};

class HaloTile : public Tile
{
    Q_OBJECT

public:
    HaloTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
             QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("halo"); }
    QSize defaultGridSize() const override { return {90, 80}; }
    QSize minimumGridSize() const override { return {44, 40}; }
    HaloView *view() const { return m_view; }
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    void showFullScreenView();  // 双击：开一个全屏的光环(设置跟这个一样)

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void guessChannels();  // 还没设置过：按名字找 A相 / Ia 这种，找不到用前三个通道

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_meter;
    HaloView *m_view;
    bool m_configured = false;
};

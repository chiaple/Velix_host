#pragma once

#include "analysis/rotorangle.h"
#include "ui/tile.h"

class QTimer;
class ChannelStore;
class RotorView;

// 转子角度(2D 截面)：画定子一圈刻度、转子和磁钢、d / q 轴，转子按实测角转；
// 估计角(HFI / SMO / 观测器……最多 3 路)和实测角(编码器)各一根指针叠在上面，左上角列出每路角度和估计角的误差。
// 调零速定位、位置环时一眼看出估计角追不追得上实际角。
//   - 设备发的角度：弧度 / 度 / 编码器计数(一圈多少计数)，电角度或者机械角
//   - 显示成电角度(一对极，d 轴就是电角度)或机械角(按极对数画 2 × p 块磁钢)，填了极对数两种可以切换
//   - 误差按电角度算，绕一圈取近的那边(−180° ~ 180°)
// 高速时没什么意义(屏幕 60 帧，转一圈只够画几次)，主要用在低速、零速定位
class RotorTile : public Tile
{
    Q_OBJECT

public:
    static constexpr int kMaxEstimates = 3;

    RotorTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("rotor"); }
    QSize defaultGridSize() const override { return {60, 56}; }
    QSize minimumGridSize() const override { return {36, 30}; }

    // 设置(测试也直接用)
    struct Settings
    {
        int measured = -1;                    // 实测角通道，-1 = 不用
        int estimates[kMaxEstimates] = {-1, -1, -1};
        RotorAngle::Unit unit = RotorAngle::Unit::Radians;
        double fullScale = 4096.0;            // 计数：一圈多少
        RotorAngle::Kind input = RotorAngle::Kind::Electrical;
        RotorAngle::Kind display = RotorAngle::Kind::Electrical;
        int polePairs = 4;
        bool view3d = false;  // 3D 转子(圆柱 + 磁钢 + 轴，斜着看)；false = 2D 截面
    };
    const Settings &settings() const { return m_settings; }
    void setSettings(const Settings &settings);
    // 某一路现在的角度(按显示方式，度)；没有数据是 NaN
    double displayedAngle(int channel) const;
    // 估计角第 i 路比实测角超前多少电角度(−180 ~ 180)；没有实测角、没数据是 NaN
    double errorDegrees(int estimate) const;

    void channelRemoved(int index) override;
    void channelInserted(int index) override;

protected:
    bool isDragAnywhere() const override { return true; }
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;

private:
    double electricalAngle(int channel) const;  // 这一路的电角度(度)；NaN = 没有
    void refresh();

    ChannelStore *m_store;
    RotorView *m_view;
    QTimer *m_timer = nullptr;
    qint64 m_lastFrames = -1;
    quint64 m_lastRewrite = 0;
    Settings m_settings;
    friend class RotorView;
};

#pragma once

#include "ui/tile.h"

class ChannelStore;
class FrameRateMeter;
class TimeWindow;
class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QLabel;
class QWidget;
class TrajectoryView;
class WaveformView;

// 3D 轨迹：X / Y 是两个通道的值，Z 是时间（最近 N 帧）。
// 鼠标拖动绕 3D 看，滚轮缩放，双击复位；X/Y 自动范围平滑，时间轴按实测帧率换算成秒。
// 不显示控件名；左上角显示 X / Y 通道名和时间范围。
class TrajectoryTile : public Tile
{
    Q_OBJECT

public:
    TrajectoryTile(const QString &title, ChannelStore *store, TimeWindow *window,
                   FrameRateMeter *rateMeter, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("trajectory"); }
    QSize defaultGridSize() const override { return {85, 70}; }
    QSize minimumGridSize() const override { return {55, 45}; }

protected:
    bool showsTitle() const override { return false; }
    bool canRename() const override { return false; }
    bool allowsEdgeDrag() const override { return false; }
    // 3D 控件只认左上角 setDragHandle 的把手，页面的“点控件/边缘拖动”路径完全关掉
    bool isInHeader(const QPoint &pos) const override { Q_UNUSED(pos); return false; }
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateButtonVisibility();
    void showViewButtons();
    void hideViewButtons();
    void showTimeView();
    void show3DView();
    void updateTimeChannels();

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_rateMeter;
    TrajectoryView *m_view;
    WaveformView *m_timeView = nullptr;
    QLabel *m_timeLabel = nullptr;
    QWidget *m_buttonBar = nullptr;
    QGraphicsOpacityEffect *m_buttonOpacity = nullptr;
    QPropertyAnimation *m_buttonFade = nullptr;
    bool m_timeMode = false;
    bool m_timeFitted = false;
};

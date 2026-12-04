#pragma once

#include "ui/tile.h"

class ChannelStore;
class FrameRateMeter;
class TimeWindow;
class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QTimer;
class QWidget;
class TrajectoryView;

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
    bool titleModeConfigurable() const override { return false; }  // 名称标签是唯一的拖动把手(边上不能拖)
    bool canRename() const override { return false; }
    bool allowsEdgeDrag() const override { return false; }
    QString titleText() const override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    void titleSizeChanged(const QSize &size) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    QRect titleHotZone() const;
    void placeButtonBar();
    void updateButtonVisibility();
    void showViewButtons();
    void hideViewButtons();

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_rateMeter;
    TrajectoryView *m_view;
    QWidget *m_buttonBar = nullptr;
    QGraphicsOpacityEffect *m_buttonOpacity = nullptr;
    QPropertyAnimation *m_buttonFade = nullptr;
    QTimer *m_hoverTimer = nullptr;
    QTimer *m_timer = nullptr;
    qint64 m_lastPaintedFrames = -1;
    quint64 m_lastRewrite = 0;
};

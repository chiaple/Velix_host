#pragma once

#include "ui/tile.h"

class ChannelStore;
class Model3DView;
class QTimer;

// 3D 姿态：低多边形飞机模型 + 透视相机。
// 横滚 / 俯仰 / 航向各绑一个通道（度），模型按姿态转；鼠标左键拖动绕任意角度看，
// 滚轮缩放，双击回到默认视角。相机的角度 / 距离也会存进布局。
//
// 优先使用 QRhi 离屏显卡渲染（macOS Metal / Windows Direct3D / Linux OpenGL，带硬件深度缓冲与 MSAA），
// 并缓存静止画面；显卡不可用或网页版自动回退软件 Z-buffer。
class AttitudeTile : public Tile
{
    Q_OBJECT

public:
    AttitudeTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("attitude"); }
    QSize defaultGridSize() const override { return {90, 65}; }
    QSize minimumGridSize() const override { return {60, 45}; }

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;

private:
    void refresh();

    ChannelStore *m_store;
    Model3DView *m_view;
    QTimer *m_timer;
};

#pragma once

#include "ui/tile.h"

class ChannelStore;
class Model3DView;
class QTimer;

// 3D 姿态：低多边形飞机模型 + 透视相机。
// 横滚 / 俯仰 / 航向各绑一个通道（度），模型按姿态转；鼠标左键拖动绕任意角度看，
// 滚轮缩放，双击回到默认视角。相机的角度 / 距离也会存进布局。
//
// 绘制是软件 3D：模型顶点先按姿态旋转，再按相机做透视投影，最后按深度从远到近画三角形。
// 不依赖 OpenGL / QRhi，网页版也能用；几十个面，60 帧很轻松。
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

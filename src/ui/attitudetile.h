#pragma once

#include "ui/tile.h"

class AttitudeView;
class ChannelStore;

// 飞行姿态仪：圆形人工地平仪，横滚 / 俯仰 / 航向各绑定一个通道（单位：度）。
// 天空和地面跟着横滚转、跟着俯仰上下移动，顶部有坡度刻度，下面有航向带；
// 数值可以在控件下方显示。右键「设置…」里绑通道、反向、俯仰刻度范围和显示选项。
// 不显示名字标签？不，还是显示(方便区分多个姿态仪)；按住表盘哪里都能拖。
class AttitudeTile : public Tile
{
    Q_OBJECT

public:
    AttitudeTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("attitude"); }
    QSize defaultGridSize() const override { return {80, 60}; }
    QSize minimumGridSize() const override { return {60, 45}; }

protected:
    bool isDragAnywhere() const override { return true; }
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();

    ChannelStore *m_store;
    AttitudeView *m_view;
};

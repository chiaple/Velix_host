#pragma once

#include "ui/tile.h"

class QTimer;
class ChannelStore;
class XYView;

// XY 散点 / 李萨如图：两路通道分别当 X、Y，最近 N 个点连成一条带余辉的轨迹。
// 默认 CH0/CH1，测试数据里正好是正弦 + 余弦，画出来是一个圆。
// 等比例打开时圆看起来是圆（不是椭圆）；通道、点数、等比例都在右键设置里改。
class XYTile : public Tile
{
    Q_OBJECT

public:
    XYTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("xy"); }
    QSize defaultGridSize() const override { return {80, 65}; }
    QSize minimumGridSize() const override { return {50, 40}; }

protected:
    bool showsTitle() const override { return false; }
    bool canRename() const override { return false; }
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    ChannelStore *m_store;
    XYView *m_view;
    QTimer *m_timer = nullptr;
    qint64 m_lastFrames = -1;
    quint64 m_lastRewrite = 0;
};

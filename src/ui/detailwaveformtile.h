#pragma once
#include "ui/tile.h"
class ChannelStore;
class TimeWindow;
class DetailWaveformView;

// 独立的实验控件：曲线直接绘制到窗口合成使用的 OpenGL framebuffer。
class DetailWaveformTile : public Tile
{
    Q_OBJECT
public:
    DetailWaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("detailwaveform"); }
    QSize defaultGridSize() const override { return {240, 60}; }
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
private:
    ChannelStore *m_store;
    TimeWindow *m_window;
    DetailWaveformView *m_view = nullptr;
    QJsonObject m_saved;
};

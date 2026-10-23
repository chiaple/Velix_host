#pragma once

#include "ui/tile.h"

class QMenu;
class ChannelStore;
class TimeWindow;
class WaveformView;

// 波形控件：标题栏有"通道"菜单，每个波形图独立选择显示哪些通道
class WaveformTile : public Tile
{
    Q_OBJECT

public:
    WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent = nullptr);

    WaveformView *view() const { return m_view; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void rebuildChannelMenu();

    ChannelStore *m_store;
    WaveformView *m_view;
    QMenu *m_channelMenu;
};

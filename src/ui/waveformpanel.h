#pragma once

#include <QWidget>

class ChannelStore;
class WaveformView;

// 波形区：上面一行操作(显示多少点、暂停、清空)，下面是波形本身
class WaveformPanel : public QWidget
{
    Q_OBJECT

public:
    explicit WaveformPanel(ChannelStore *store, QWidget *parent = nullptr);

private:
    WaveformView *m_view;
};

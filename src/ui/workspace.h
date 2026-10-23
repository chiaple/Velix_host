#pragma once

#include <QList>
#include <QWidget>

class QComboBox;
class QLabel;
class QVBoxLayout;
class ChannelStore;
class Tile;
class TimeWindow;

// 工作台：放多个控件(Tile)的区域。上面一行是工作台的操作：添加波形、排列方式、
// 显示多少点、暂停、清空；下面按排列方式摆放控件。
// 所有波形图共用一个 TimeWindow，显示点数和暂停对所有图同时生效
class Workspace : public QWidget
{
    Q_OBJECT

public:
    enum class Arrangement {
        Stack,  // 上下排列，分隔条可以拖动调整高度
        Grid,   // 两列网格
    };

    explicit Workspace(ChannelStore *store, QWidget *parent = nullptr);

    // showAllChannels：新图是否默认显示全部通道(第一个图显示全部，后加的从空白开始自己选)
    void addWaveform(bool showAllChannels = false);

private:
    void removeTile(Tile *tile);
    void relayout();

    ChannelStore *m_store;
    TimeWindow *m_window;

    QList<Tile *> m_tiles;
    Arrangement m_arrangement = Arrangement::Stack;
    int m_nextNumber = 1;  // 新波形图的编号

    QVBoxLayout *m_layout;
    QWidget *m_container = nullptr;  // 当前摆放控件的容器，换排列方式时整个换掉
    QLabel *m_emptyHint;
};

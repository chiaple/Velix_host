#pragma once

#include <QWidget>

class ChannelStore;

// 右侧通道列表：颜色、名称、实时数值、单位，勾选框控制波形里显示哪些通道
class ChannelPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChannelPanel(ChannelStore *store, QWidget *parent = nullptr);

private:
    void setAllVisible(bool visible);

    ChannelStore *m_store;
};

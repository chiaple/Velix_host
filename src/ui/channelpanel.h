#pragma once

#include <QWidget>

class ChannelStore;

// 右侧通道列表：颜色、名称、实时数值、单位。
// 哪个波形图显示哪些通道，在各个图标题栏的"通道"菜单里选
class ChannelPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChannelPanel(ChannelStore *store, QWidget *parent = nullptr);
};

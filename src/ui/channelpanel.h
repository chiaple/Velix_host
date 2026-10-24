#pragma once

#include <QWidget>

class ChannelStore;

// 通道列表(侧边栏的「通道」标签)：颜色、名称、实时数值、单位。
// 哪个波形图显示哪些通道，在各个图标题栏的"通道"菜单里选
class ChannelPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChannelPanel(ChannelStore *store, QWidget *parent = nullptr);

signals:
    void countChanged(int count);  // 通道数变了，侧边栏写到标签上
};

#pragma once

#include <QWidget>

class ChannelStore;
class VirtualChannelManager;
class FunctionManager;

// 通道列表(侧边栏的「通道」标签)：颜色、名称、实时数值、单位。
// 哪个波形图显示哪些通道，在各个图右键菜单的"通道"里选
class ChannelPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChannelPanel(ChannelStore *store, VirtualChannelManager *virtualChannels,
                          FunctionManager *functions, QWidget *parent = nullptr);

signals:
    void channelsRequested(const QList<int> &channels);
    void countChanged(int count);  // 通道数变了，侧边栏写到标签上
};

#pragma once

#include <QList>

class ChannelStore;
class QListWidget;
class QWidget;

// 设置对话框里「选哪几个通道」的勾选列表：柱状图、热力图这种一次看好几个通道的控件用。
// 一个都不勾 = 显示全部通道(通道多了少了跟着变)
namespace ChannelCheckList {

QListWidget *create(const ChannelStore *store, const QList<int> &checked, QWidget *parent);
QList<int> checked(const QListWidget *list);

// 控件实际要画哪些通道：channels 空 = 全部；超出现有通道的跳过
QList<int> resolve(const ChannelStore *store, const QList<int> &channels);

// 删 / 插了一个 function 通道，记着的编号跟着挪；被删的那个从列表里拿掉
void channelRemoved(QList<int> &channels, int index);
void channelInserted(QList<int> &channels, int index);

}  // namespace ChannelCheckList

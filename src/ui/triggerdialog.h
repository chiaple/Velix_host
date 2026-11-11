#pragma once

class QWidget;
class ChannelStore;
class TimeWindow;

// 「触发设置」对话框：触发通道、边沿、电平、回差、模式、触发点位置。
// 触发是所有波形图共用的(记在 TimeWindow 里)，哪个波形图的右键菜单都能打开它
namespace TriggerDialog {

// 弹出对话框，点「确定」就把设置写进 window 并打开触发，返回 true；取消返回 false。
// preferredChannel：还没选过触发通道时默认选它(打开对话框的那个图画的第一个通道)
bool edit(QWidget *parent, ChannelStore *store, TimeWindow *window, int preferredChannel);

// 这个通道在画面上这一段数据的最大、最小值的中间：触发电平的默认值。没有数据返回 0
double middleLevel(const ChannelStore *store, const TimeWindow *window, int channel);

} // namespace TriggerDialog

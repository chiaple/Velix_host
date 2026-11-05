#pragma once

#include <QObject>

class QWidget;

// 界面上的说明文字(虚线框提示、对话框里的灰字说明、侧边栏空白时的引导)统一一个开关：
// 「设置」→「常规」→「显示说明文字」。新装默认显示，熟悉了可以关掉省地方。
// 报错、预览、搜索没结果这类跟着操作变的提示不算说明，不受开关管。
namespace HelpText {

bool shown();
void setShown(bool shown);

// 开关变了发 changed：有自己显示条件的说明(比如列表空了才显示)接上它重新算
class Notifier : public QObject
{
    Q_OBJECT
signals:
    void changed(bool shown);
};
Notifier *notifier();

// 纯说明：按开关显示 / 隐藏，开关改了跟着变。在表单里(QFormLayout)时整行一起藏，不留空行
void attach(QWidget *widget);
// 按开关显示 / 隐藏一个说明(visible 是它自己的显示条件，最后显示的是 visible && shown())
void apply(QWidget *widget, bool visible = true);

}  // namespace HelpText

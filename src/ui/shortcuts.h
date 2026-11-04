#pragma once

#include <QHash>
#include <QKeySequence>
#include <QList>
#include <QObject>
#include <QString>

// 快捷键：一张固定的功能表(每项对应程序里一个真实操作)，按键用户可以在「设置 → 快捷键」里改。
// 存在 QSettings 的 "shortcuts2" 里：{"connect": "Ctrl+Shift+K", "pause": "", ...}，
// 没有这一项 = 用默认；空字符串 = 用户清掉了，不要快捷键。
// 默认都是 Ctrl(macOS 上是 ⌘)+ Shift + 字母：终端模式下 Ctrl + 字母要发给设备，不跟它抢
namespace Shortcuts {

struct Action
{
    QString id;     // 存设置用，别改
    QString title;  // 界面上显示
    QKeySequence defaultKey;
};

QList<Action> actions();
QHash<QString, QKeySequence> load();  // 每个功能现在的按键(没改过的是默认)
void save(const QHash<QString, QKeySequence> &keys);

// 存了以后发 changed，主窗口重新套一遍按键，马上生效
class Notifier : public QObject
{
    Q_OBJECT
signals:
    void changed();
};
Notifier *notifier();

} // namespace Shortcuts

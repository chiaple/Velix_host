#include "ui/helptext.h"

#include <QFormLayout>
#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <QWidget>

namespace HelpText {

namespace {
const char kKey[] = "ui/showHelp";
}

bool shown()
{
    return QSettings().value(QLatin1String(kKey), true).toBool();  // 新装默认显示
}

void setShown(bool on)
{
    if (shown() == on)
        return;
    QSettings().setValue(QLatin1String(kKey), on);
    emit notifier()->changed(on);
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

void apply(QWidget *widget, bool visible)
{
    const bool on = visible && shown();
    // 在表单里：整行(连同左边的空标签、行距)一起藏
    if (QWidget *parent = widget->parentWidget()) {
        for (QFormLayout *form : parent->findChildren<QFormLayout *>()) {
            if (form->indexOf(widget) >= 0) {
                form->setRowVisible(widget, on);
                return;
            }
        }
    }
    widget->setVisible(on);
}

void attach(QWidget *widget)
{
    widget->setProperty("help", true);
    if (!shown())
        widget->setVisible(false);  // 还没放进布局时先藏起来，免得打开时闪一下
    // 放进表单是在 attach 之后：下一轮事件循环再按表单整行处理一次
    QPointer<QWidget> guard(widget);
    QTimer::singleShot(0, widget, [guard] {
        if (guard && !shown())
            apply(guard);
    });
    QObject::connect(notifier(), &Notifier::changed, widget, [widget](bool) { apply(widget); });
}

}  // namespace HelpText

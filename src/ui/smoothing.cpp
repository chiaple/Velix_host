#include "ui/smoothing.h"

#include <QSettings>

namespace Smoothing {

namespace {
const char kTimelineKey[] = "smoothing/timeline";
const char kAxisKey[] = "smoothing/axis";

void set(const char *key, bool on)
{
    QSettings settings;
    if (settings.value(QLatin1String(key), true).toBool() == on)
        return;
    settings.setValue(QLatin1String(key), on);
    emit notifier()->changed();
}
}  // namespace

bool timeline()
{
    return QSettings().value(QLatin1String(kTimelineKey), true).toBool();
}

void setTimeline(bool on)
{
    set(kTimelineKey, on);
}

bool axis()
{
    return QSettings().value(QLatin1String(kAxisKey), true).toBool();
}

void setAxis(bool on)
{
    set(kAxisKey, on);
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

}  // namespace Smoothing

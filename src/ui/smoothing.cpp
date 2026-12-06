#include "ui/smoothing.h"

#include <QSettings>

#include <cmath>

namespace Smoothing {

namespace {
const char kTimelineKey[] = "smoothing/timeline";
const char kAxisKey[] = "smoothing/axis";
const char kMaxFpsKey[] = "display/waveformMaxFps";
const char kGpuKey[] = "display/waveformGpu";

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

int waveformMaxFps()
{
    return qMax(0, QSettings().value(QLatin1String(kMaxFpsKey), 0).toInt());
}

void setWaveformMaxFps(int fps)
{
    fps = qMax(0, fps);
    if (waveformMaxFps() == fps)
        return;
    QSettings().setValue(QLatin1String(kMaxFpsKey), fps);
    emit notifier()->changed();
}

bool waveformGpu()
{
#ifdef Q_OS_MACOS
    const bool fallback = true;
#else
    const bool fallback = false;
#endif
    return QSettings().value(QLatin1String(kGpuKey), fallback).toBool();
}

void setWaveformGpu(bool on)
{
    QSettings().setValue(QLatin1String(kGpuKey), on);  // 重启后生效，不用通知已经建好的示波器
}

int frameDivisor(double screenRate, int maxFps)
{
    if (maxFps <= 0 || !(screenRate > 1.0))
        return 1;
    // 多画一点点不算超(比如 60.0x Hz 的屏幕设 60)：留 2% 余量
    return qMax(1, int(std::ceil(screenRate / double(maxFps) - 0.02)));
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

}  // namespace Smoothing

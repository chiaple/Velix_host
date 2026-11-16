#pragma once

#include <QColor>
#include <QImage>
#include <QLineF>
#include <QRectF>
#include <QString>
#include <QVector>
#include <memory>

// 仅在 GUI 线程调用。只加速曲线层；返回普通透明图像，窗口、背景、坐标轴和交互仍走原来的 QWidget 路径。
class WaveformGpuRenderer
{
public:
    struct Stroke { QColor color; QVector<QLineF> lines; };
    WaveformGpuRenderer();
    ~WaveformGpuRenderer();
    bool initialize();
    void warmUp(const QSize &physicalSize = QSize(16, 16), double dpr = 1.0);
    void releaseFrame();
    QImage render(const QSize &physicalSize, double dpr, const QRectF &clip, const QVector<Stroke> &strokes);
    QString description() const;
    quint64 frameAllocationCount() const;
    struct Timings { double context = 0, allocation = 0, drawing = 0, resolve = 0, readback = 0; };
    Timings lastTimings() const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

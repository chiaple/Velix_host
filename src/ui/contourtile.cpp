#include "ui/contourtile.h"
#include "analysis/imagecontour.h"
#include "ui/theme.h"
#include "ui/latestcomputation.h"
#include <QPainter>
#include <QPainterPath>
#include <QDialog>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QSpinBox>
#include <QComboBox>
#include <cmath>

class ContourView : public QWidget
{
public:
    using QWidget::QWidget;
    QVector<QPointF> points;
    QSize sourceSize;
    bool signalsView = false;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Theme::color("plotBg"));
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF area = QRectF(rect()).adjusted(0, 0, -1, -24);
        if (area.width() <= 0 || area.height() <= 0) return;
        painter.setPen(Theme::color("plotGrid"));
        for (int i = 0; i <= 4; ++i) {
            const double t = i / 4.0;
            painter.drawLine(QPointF(area.left() + area.width() * t, area.top()), QPointF(area.left() + area.width() * t, area.bottom()));
            painter.drawLine(QPointF(area.left(), area.top() + area.height() * t), QPointF(area.right(), area.top() + area.height() * t));
        }
        painter.setPen(Theme::color("mutedText"));
        if (points.isEmpty()) {
            painter.drawText(area, Qt::AlignCenter, tr("等待图像轮廓\n右键设置图像编号、阈值和目标颜色"));
            return;
        }
        painter.drawText(QRectF(120, 4, qMax(0.0, area.width() - 124), 20), Qt::AlignRight, signalsView
            ? tr("X / Y 坐标 · 轮廓采样曲线") : tr("XY 轮廓 · 图像中心为原点"));
        double xmin = points.first().x(), xmax = xmin, ymin = points.first().y(), ymax = ymin;
        for (const auto &point : points) {
            xmin = qMin(xmin, point.x()); xmax = qMax(xmax, point.x());
            ymin = qMin(ymin, point.y()); ymax = qMax(ymax, point.y());
        }
        const double low = qMin(xmin, ymin), high = qMax(xmax, ymax);
        const double span = qMax(1.0, high - low) * 1.06;
        const double middle = (low + high) * 0.5;
        const double scale = qMin(area.width() / qMax(1.0, xmax - xmin), area.height() / qMax(1.0, ymax - ymin)) * 0.96;
        const QPointF center((xmin + xmax) * 0.5, (ymin + ymax) * 0.5);
        QPainterPath xPath, yPath;
        for (int i = 0; i < points.size(); ++i) {
            const auto &p = points[i];
            const QPointF xy = signalsView
                ? QPointF(area.left() + double(i) / (points.size() - 1) * area.width(), area.center().y() - (p.x() - middle) / span * area.height())
                : QPointF(area.center().x() + (p.x() - center.x()) * scale, area.center().y() - (p.y() - center.y()) * scale);
            const QPointF yy(xy.x(), area.center().y() - (p.y() - middle) / span * area.height());
            if (i == 0) { xPath.moveTo(xy); yPath.moveTo(yy); }
            else { xPath.lineTo(xy); yPath.lineTo(yy); }
        }
        painter.save();
        painter.setClipRect(area);
        painter.setPen(QPen(Theme::color("accent"), 1.8));
        painter.drawPath(xPath);
        if (signalsView) {
            painter.setPen(QPen(Theme::color("warning"), 1.8, Qt::DashLine));
            painter.drawPath(yPath);
        }
        painter.restore();
        painter.setPen(Theme::color("mutedText"));
        painter.drawText(QRectF(4, area.bottom() + 3, area.width() - 8, 20), signalsView
            ? tr("采样序号 0–%1（非时间轴） · X 实线 / Y 虚线 · px").arg(points.size() - 1)
            : tr("X / Y · px · %1 个轮廓点").arg(points.size()));
    }
};

ContourTile::ContourTile(const QString &title, QWidget *parent)
    : Tile(title, parent), m_view(new ContourView(this))
{
    setContent(m_view);
    enableSettings();
    m_computation = new LatestComputation<QVector<QPointF>>(this, [this](QVector<QPointF> points) {
        m_view->points = std::move(points);
        m_view->update();
    });
}
void ContourTile::receiveImage(int id, const QImage &image)
{
    if (id != m_id || image.isNull()) return;
    m_latest = image;
    rebuild();
}
void ContourTile::rebuild()
{
    m_view->sourceSize = m_latest.size();
    if (m_latest.isNull()) {
        m_computation->invalidate();
        m_view->points.clear();
    } else {
        m_computation->submit([image = m_latest, threshold = m_threshold, dark = m_dark, samples = m_samples] {
            return ImageContour::extract(image, threshold, dark, samples);
        });
    }
    m_view->update();
}
QVector<QPointF> ContourTile::points() const { return m_view->points; }
QJsonObject ContourTile::saveSettings() const
{
    return {{"imageId", m_id}, {"threshold", m_threshold}, {"samples", m_samples},
            {"dark", m_dark}, {"view", m_view->signalsView ? "signals" : "xy"}};
}
void ContourTile::loadSettings(const QJsonObject &json)
{
    m_id = qBound(0, json.value("imageId").toInt(), 255);
    m_threshold = qBound(0, json.value("threshold").toInt(128), 255);
    m_samples = qBound(16, json.value("samples").toInt(1024), 4096);
    m_dark = json.value("dark").toBool(true);
    m_view->signalsView = json.value("view").toString() == QLatin1String("signals");
    m_latest = {};
    rebuild();
}
void ContourTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("图像轮廓设置"));
    auto *form = new QFormLayout(&dialog);
    auto makeSpin = [&](const QString &label, int low, int high, int value) {
        auto *spin = new QSpinBox(&dialog);
        spin->setRange(low, high); spin->setValue(value); form->addRow(label, spin); return spin;
    };
    auto *id = makeSpin(tr("图像编号"), 0, 255, m_id);
    auto *threshold = makeSpin(tr("二值化阈值"), 0, 255, m_threshold);
    auto *samples = makeSpin(tr("轮廓采样点数"), 16, 4096, m_samples);
    auto *color = new QComboBox(&dialog);
    color->addItems({tr("深色目标 / 浅色背景"), tr("浅色目标 / 深色背景")});
    color->setCurrentIndex(m_dark ? 0 : 1);
    form->addRow(tr("目标颜色"), color);
    auto *view = new QComboBox(&dialog);
    view->addItems({tr("XY 轮廓"), tr("X / Y 采样曲线")});
    view->setCurrentIndex(m_view->signalsView ? 1 : 0);
    form->addRow(tr("显示内容"), view);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    m_computation->invalidate();
    if (m_id != id->value()) m_latest = {};
    m_id = id->value(); m_threshold = threshold->value(); m_samples = samples->value();
    m_dark = color->currentIndex() == 0;
    m_view->signalsView = view->currentIndex() == 1;
    rebuild();
}

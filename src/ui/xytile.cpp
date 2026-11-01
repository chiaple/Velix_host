#include "ui/xytile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QPainter>
#include <QPainterPath>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "data/channelstore.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {
constexpr int kTrailBuckets = 12;
}

// 画布：只负责把最近 N 个 (X,Y) 点画出来，带一点余辉
class XYView : public QWidget
{
public:
    explicit XYView(ChannelStore *store, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_store(store)
    {
    }

    int xChannel = 0;
    int yChannel = 1;
    int sampleCount = 2000;
    bool equalAspect = true;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), PlotStyle::background());

        const QRectF area = rect().adjusted(6, 6, -6, -6);
        if (area.width() < 100 || area.height() < 80)
            return;

        const double left = 44;
        const double bottom = 26;
        const double top = 30;  // 给左上角浮着的控件名字留位置，别压在刻度上
        const double right = 8;
        QRectF plot(area.left() + left, area.top() + top,
                    area.width() - left - right, area.height() - top - bottom);
        if (plot.width() < 30 || plot.height() < 30)
            return;

        const ChannelStore::Channel *xChannelInfo = channelInfo(xChannel);
        const ChannelStore::Channel *yChannelInfo = channelInfo(yChannel);
        const QString xName = channelName(xChannel);
        const QString yName = channelName(yChannel);
        const QString xUnit = xChannelInfo ? xChannelInfo->unit : QString();
        const QString yUnit = yChannelInfo ? yChannelInfo->unit : QString();

        std::vector<QPointF> points;
        double xMin = std::numeric_limits<double>::max();
        double xMax = std::numeric_limits<double>::lowest();
        double yMin = std::numeric_limits<double>::max();
        double yMax = std::numeric_limits<double>::lowest();

        if (xChannelInfo && yChannelInfo) {
            const qsizetype count = std::min({xChannelInfo->samples.size(),
                                              yChannelInfo->samples.size(),
                                              qsizetype(sampleCount)});
            const qsizetype xStart = xChannelInfo->samples.size() - count;
            const qsizetype yStart = yChannelInfo->samples.size() - count;
            points.reserve(size_t(count));
            for (qsizetype i = 0; i < count; ++i) {
                const float x = xChannelInfo->samples.at(xStart + i);
                const float y = yChannelInfo->samples.at(yStart + i);
                if (std::isfinite(x) && std::isfinite(y)) {
                    points.emplace_back(x, y);
                    xMin = std::min(xMin, double(x));
                    xMax = std::max(xMax, double(x));
                    yMin = std::min(yMin, double(y));
                    yMax = std::max(yMax, double(y));
                } else {
                    points.emplace_back(std::numeric_limits<double>::quiet_NaN(),
                                        std::numeric_limits<double>::quiet_NaN());
                }
            }
        }

        if (points.empty() || xMin > xMax || yMin > yMax) {
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        // 坐标轴范围。等比例时 X/Y 用同一个范围，圆看起来才是圆
        auto niceBounds = [](double low, double high, double *niceLow, double *niceHigh, double *step) {
            if (high - low < 1e-9) {
                low -= 0.5;
                high += 0.5;
            }
            const double padding = (high - low) * 0.08;
            low -= padding;
            high += padding;
            double nice = PlotStyle::niceStep(high - low, 5);
            if (!(nice > 0.0))
                nice = 1.0;
            *niceLow = std::floor(low / nice) * nice;
            *niceHigh = std::ceil(high / nice) * nice;
            if (*niceHigh - *niceLow < nice)
                *niceHigh = *niceLow + nice;
            *step = nice;
        };

        double step = 1.0;
        double axisMinX = xMin;
        double axisMaxX = xMax;
        double axisMinY = yMin;
        double axisMaxY = yMax;
        if (equalAspect) {
            const double low = std::min(xMin, yMin);
            const double high = std::max(xMax, yMax);
            niceBounds(low, high, &axisMinX, &axisMaxX, &step);
            axisMinY = axisMinX;
            axisMaxY = axisMaxX;
        } else {
            double stepX = 1.0;
            double stepY = 1.0;
            niceBounds(xMin, xMax, &axisMinX, &axisMaxX, &stepX);
            niceBounds(yMin, yMax, &axisMinY, &axisMaxY, &stepY);
            step = std::min(stepX, stepY);
        }

        if (equalAspect) {
            const double side = std::min(plot.width(), plot.height());
            plot = QRectF(plot.center().x() - side / 2, plot.center().y() - side / 2, side, side);
        }

        QFont font = painter.font();
        font.setPixelSize(qBound(8, int(height() * 0.035), 11));
        painter.setFont(font);

        auto mapX = [&](double value) {
            return plot.left() + (value - axisMinX) / (axisMaxX - axisMinX) * plot.width();
        };
        auto mapY = [&](double value) {
            return plot.bottom() - (value - axisMinY) / (axisMaxY - axisMinY) * plot.height();
        };

        // 网格 + 刻度数字
        painter.setPen(QPen(PlotStyle::grid(), 1.0));
        const int maxTicks = 40;
        int tickCount = 0;
        for (double value = std::ceil(axisMinX / step) * step;
             value <= axisMaxX + step * 0.01 && tickCount < maxTicks; value += step, ++tickCount) {
            const double x = mapX(value);
            painter.setPen(QPen(PlotStyle::grid(), 1.0));
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            painter.setPen(PlotStyle::axisText());
            const QString label = QString::number(value, 'g', 4);
            painter.drawText(QRectF(x - 40, plot.bottom() + 3, 80, 16),
                             Qt::AlignHCenter | Qt::AlignTop, label);
        }
        tickCount = 0;
        for (double value = std::ceil(axisMinY / step) * step;
             value <= axisMaxY + step * 0.01 && tickCount < maxTicks; value += step, ++tickCount) {
            const double y = mapY(value);
            painter.setPen(QPen(PlotStyle::grid(), 1.0));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setPen(PlotStyle::axisText());
            const QString label = QString::number(value, 'g', 4);
            painter.drawText(QRectF(area.left(), y - 8, left - 6, 16),
                             Qt::AlignRight | Qt::AlignVCenter, label);
        }

        // 零轴稍微亮一点
        QColor zero = PlotStyle::axisText();
        zero.setAlpha(120);
        painter.setPen(QPen(zero, 1.2));
        if (axisMinX < 0 && axisMaxX > 0)
            painter.drawLine(QPointF(mapX(0), plot.top()), QPointF(mapX(0), plot.bottom()));
        if (axisMinY < 0 && axisMaxY > 0)
            painter.drawLine(QPointF(plot.left(), mapY(0)), QPointF(plot.right(), mapY(0)));

        // 轨迹余辉：按新旧分成几层，旧的点透明度低
        std::array<QPainterPath, kTrailBuckets> paths;
        for (size_t i = 1; i < points.size(); ++i) {
            const QPointF &previous = points[i - 1];
            const QPointF &current = points[i];
            if (!std::isfinite(previous.x()) || !std::isfinite(current.x()))
                continue;
            const int age = int(points.size() - 1 - i);
            const int bucket = std::min(kTrailBuckets - 1,
                                        age * kTrailBuckets / qMax(1, int(points.size())));
            paths[bucket].moveTo(mapX(previous.x()), mapY(previous.y()));
            paths[bucket].lineTo(mapX(current.x()), mapY(current.y()));
        }

        QColor trail = PlotStyle::manualText();
        for (int bucket = kTrailBuckets - 1; bucket >= 0; --bucket) {
            if (paths[bucket].isEmpty())
                continue;
            trail.setAlpha(30 + (kTrailBuckets - 1 - bucket) * 15);
            painter.setPen(QPen(trail, 1.8));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(paths[bucket]);
        }

        // 最新的点：加个小光点
        for (qsizetype i = qsizetype(points.size()) - 1; i >= 0; --i) {
            if (!std::isfinite(points[size_t(i)].x()))
                continue;
            const QPointF latest(mapX(points[size_t(i)].x()), mapY(points[size_t(i)].y()));
            QColor glow = PlotStyle::manualText();
            glow.setAlpha(60);
            painter.setPen(Qt::NoPen);
            painter.setBrush(glow);
            painter.drawEllipse(latest, 7, 7);
            glow.setAlpha(240);
            painter.setBrush(glow);
            painter.drawEllipse(latest, 3, 3);
            break;
        }

        drawLegend(painter, plot, xName, xUnit, yName, yUnit,
                   xChannelInfo ? xChannelInfo->color : PlotStyle::manualText(),
                   yChannelInfo ? yChannelInfo->color : PlotStyle::manualText());
    }

private:
    const ChannelStore::Channel *channelInfo(int index) const
    {
        if (index < 0 || index >= m_store->count())
            return nullptr;
        return &m_store->channel(index);
    }

    QString channelName(int index) const
    {
        return index >= 0 && index < m_store->count() ? m_store->channel(index).name
                                                       : QStringLiteral("CH%1").arg(index);
    }

    void drawHint(QPainter &painter, const QString &text)
    {
        QFont font = painter.font();
        font.setPixelSize(qBound(9, int(height() * 0.04), 12));
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QRectF box(0, height() / 2.0 - 14, width(), 28);
        painter.setPen(Theme::color(QStringLiteral("mutedText")));
        painter.drawText(box, Qt::AlignCenter, text);
    }

    void drawLegend(QPainter &painter, const QRectF &plot,
                    const QString &xName, const QString &xUnit,
                    const QString &yName, const QString &yUnit,
                    const QColor &xColor, const QColor &yColor)
    {
        if (plot.width() < 180 || plot.height() < 120)
            return;
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QString xText = QStringLiteral("X  %1%2").arg(xName,
                                                             xUnit.isEmpty() ? QString()
                                                                             : QStringLiteral(" [%1]").arg(xUnit));
        const QString yText = QStringLiteral("Y  %1%2").arg(yName,
                                                             yUnit.isEmpty() ? QString()
                                                                             : QStringLiteral(" [%1]").arg(yUnit));
        const double width = std::max(metrics.horizontalAdvance(xText),
                                      metrics.horizontalAdvance(yText)) + 14;
        const double height = metrics.height() * 2 + 8;
        const QRectF box(plot.right() - width - 6, plot.top() + 6, width, height);
        painter.setPen(Qt::NoPen);
        painter.setBrush(PlotStyle::overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(xColor);
        painter.drawText(QRectF(box.left() + 7, box.top() + 2, box.width() - 10, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, xText);
        painter.setPen(yColor);
        painter.drawText(QRectF(box.left() + 7, box.top() + 2 + metrics.height(), box.width() - 10,
                                metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, yText);
    }

    ChannelStore *m_store;
};

XYTile::XYTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new XYView(store, this))
{
    enableSettings();
    setContent(m_view);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            m_view->update();
    });
    timer->start(16);
}

void XYTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("XY 散点设置"));

    const int maxChannel = qMax(m_view->xChannel, m_view->yChannel);
    const int count = qMax(qMax(m_store->count(), maxChannel + 1), 2);
    auto makeChannelBox = [this, count, &dialog](int current) {
        auto *box = new QComboBox(&dialog);
        for (int i = 0; i < count; ++i) {
            const QString name = i < m_store->count() ? m_store->channel(i).name
                                                       : QStringLiteral("CH%1").arg(i);
            box->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
        }
        box->setCurrentIndex(qBound(0, current, count - 1));
        return box;
    };
    auto *xBox = makeChannelBox(m_view->xChannel);
    auto *yBox = makeChannelBox(m_view->yChannel);

    auto *points = new QSpinBox(&dialog);
    points->setRange(100, 20000);
    points->setSingleStep(100);
    points->setValue(m_view->sampleCount);
    points->setSuffix(tr(" 点"));

    auto *equal = new QCheckBox(tr("等比例（圆看起来是圆，不是椭圆）"), &dialog);
    equal->setChecked(m_view->equalAspect);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(tr("轨迹点数"), points);
    form->addRow(QString(), equal);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->xChannel = xBox->currentData().toInt();
    m_view->yChannel = yBox->currentData().toInt();
    m_view->sampleCount = points->value();
    m_view->equalAspect = equal->isChecked();
    m_view->update();
}

QJsonObject XYTile::saveSettings() const
{
    return {{"x", m_view->xChannel},
            {"y", m_view->yChannel},
            {"points", m_view->sampleCount},
            {"equal", m_view->equalAspect}};
}

void XYTile::loadSettings(const QJsonObject &settings)
{
    m_view->xChannel = qMax(0, settings.value("x").toInt(0));
    m_view->yChannel = qMax(0, settings.value("y").toInt(1));
    m_view->sampleCount = qBound(100, settings.value("points").toInt(2000), 20000);
    m_view->equalAspect = settings.value("equal").toBool(true);
    m_view->update();
}

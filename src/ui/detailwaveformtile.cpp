#include "ui/detailwaveformtile.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "analysis/binning.h"
#include "ui/theme.h"
#include <QActionGroup>
#include <QGuiApplication>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QWheelEvent>
#include <cmath>
#include <algorithm>
#include <map>
#include <limits>

#if defined(VELIX_HAS_DIRECT_OPENGL)
#include <QOpenGLWidget>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QSurfaceFormat>

class DetailWaveformView : public QOpenGLWidget
{
public:
    DetailWaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent)
        : QOpenGLWidget(parent), store(store), time(window)
    {
        QSurfaceFormat f = format();
        f.setSamples(4);
        f.setAlphaBufferSize(8);
        setFormat(f);
        // 透明区域也由本控件绘制，避免 AlwaysStackOnTop 遮住关闭按钮等兄弟控件。
        setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
        setMouseTracking(true);
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer, &QTimer::timeout, this, [this] {
            if (isVisible() && ((!time->isPaused() && lastTotal != this->store->totalFrames())
                || time->isTransitioning() || time->isZooming()
                || std::isfinite(time->playbackPresentationEnd()))) update();
        });
        QObject::connect(time, &TimeWindow::changed, this, [this] { update(); });
        QObject::connect(time, &TimeWindow::transitionStep, this, [this] { update(); });
        QObject::connect(store, &ChannelStore::channelsChanged, this, [this] { traces.clear(); update(); });
        QObject::connect(store, &ChannelStore::dataCleared, this, [this] { traces.clear(); update(); });
    }
    QList<int> channels{0};
    bool automatic = true;
    double low = -1, high = 1;
    int fps = 60;
    void invalidate() { traces.clear(); update(); }
    void restartTimer() { if (isVisible()) timer.start(qMax(1, int(std::ceil(1000.0 / fps)))); }
protected:
    void showEvent(QShowEvent *event) override { QOpenGLWidget::showEvent(event); restartTimer(); }
    void hideEvent(QHideEvent *event) override { timer.stop(); QOpenGLWidget::hideEvent(event); }
    void initializeGL() override
    {
        qInfo().noquote() << QStringLiteral("细节波形直接 GPU 绘制：%1")
            .arg(QString::fromLatin1(reinterpret_cast<const char *>(context()->functions()->glGetString(GL_RENDERER))));
    }
    QRectF plotRect() const { return QRectF(rect()).adjusted(60, 35, -16, -30); }
    void paintGL() override
    {
        // 不调用 toImage/grabFramebuffer/readPixels；QOpenGLWidget 的纹理由 Qt 直接合成。
        QPainter painter(this);
        painter.fillRect(rect(), Theme::color(QStringLiteral("plotBg")));
        const QRectF plot = plotRect();
        if (plot.width() < 2 || plot.height() < 2) return;
        const auto range = time->currentRange();
        const double span = qMax<qsizetype>(1, range.count - 1);
        lastTotal = store->totalFrames();
        double minimum = std::numeric_limits<double>::infinity();
        double maximum = -minimum;
        const double binSize = qMax(1.0, span / (plot.width() * devicePixelRatioF()));
        for (int channel : channels) {
            if (channel < 0 || channel >= store->count()) continue;
            auto &trace = traces[channel];
            const bool changed = trace.first != range.first || trace.count != range.count
                || trace.absolute != range.firstFrameNumber || trace.binSize != binSize || trace.total != lastTotal;
            if (changed) {
                const auto points = trace.cache.update(store->channel(channel).samples, range.first,
                                                      range.count, range.firstFrameNumber, binSize);
                // 路径缓存保持数据坐标；纵轴缩放不重新遍历样本或重建路径。
                if (points.size() != trace.points.size() || !std::equal(points.begin(), points.end(), trace.points.begin(),
                    [](const auto &a, const auto &b) { return a.offset == b.offset && (a.value == b.value
                        || (std::isnan(a.value) && std::isnan(b.value))); })) {
                    trace.path = QPainterPath();
                    bool started = false;
                    for (const auto &point : points) {
                        if (!std::isfinite(point.value)) { started = false; continue; }
                        QPointF position(double(point.offset), point.value);
                        if (started) trace.path.lineTo(position); else trace.path.moveTo(position);
                        started = true;
                    }
                    trace.points = points;
                }
                trace.minimum = std::numeric_limits<double>::infinity(); trace.maximum = -trace.minimum;
                for (const auto &point : points) if (std::isfinite(point.value)) {
                    trace.minimum = qMin(trace.minimum, double(point.value)); trace.maximum = qMax(trace.maximum, double(point.value));
                }
                trace.first = range.first; trace.count = range.count; trace.absolute = range.firstFrameNumber;
                trace.binSize = binSize; trace.total = lastTotal;
            }
            minimum = qMin(minimum, trace.minimum); maximum = qMax(maximum, trace.maximum);
        }
        if (automatic && std::isfinite(minimum)) {
            const double padding = qMax((maximum - minimum) * .06, qMax(1e-6, std::abs(maximum) * .01));
            low = minimum - padding; high = maximum + padding;
        }
        painter.setPen(Theme::color(QStringLiteral("plotGrid")));
        for (int i = 0; i <= 4; ++i) {
            double x = plot.left() + plot.width() * i / 4;
            double y = plot.top() + plot.height() * i / 4;
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        painter.setPen(Theme::color(QStringLiteral("text")));
        for (int i = 0; i <= 4; ++i) {
            const double y = plot.top() + plot.height() * i / 4;
            painter.drawText(QRectF(2, y - 10, 54, 20), Qt::AlignRight | Qt::AlignVCenter,
                             QString::number(high - (high - low) * i / 4, 'g', 5));
            const double frame = range.firstFrameNumber - range.fraction + span * i / 4;
            const QString label = time->hasFrameInterval()
                ? QString::number(time->secondsOfFrame(frame), 'g', 5) + QStringLiteral(" s")
                : QString::number(frame, 'f', 0);
            double x = plot.left() + plot.width() * i / 4;
            painter.drawText(QRectF(x - 42, plot.bottom() + 4, 84, 22), Qt::AlignCenter, label);
        }
        double legendX = plot.left() + 130;
        for (int channel : channels) {
            if (channel < 0 || channel >= store->count()) continue;
            const QString name = store->channel(channel).name;
            double labelWidth = painter.fontMetrics().horizontalAdvance(name) + 24;
            if (legendX + labelWidth > plot.right() - 300) break;
            painter.setPen(store->channel(channel).color);
            painter.drawText(QRectF(legendX, 6, labelWidth, 24), Qt::AlignVCenter, name);
            legendX += labelWidth;
        }
        painter.setPen(Theme::color(QStringLiteral("text")));
        painter.drawText(QRectF(plot.left(), 6, qMax(1.0, plot.width() - 24), 24), Qt::AlignRight,
                         tr("GPU 直绘 · %1 点 · %2 FPS 上限").arg(range.count).arg(fps));
        if (range.count < 2 || channels.isEmpty()) {
            painter.drawText(plot, Qt::AlignCenter, tr("右键选择通道，连接后显示波形")); return;
        }
        painter.save();
        painter.setClipRect(plot);
        painter.setRenderHint(QPainter::Antialiasing);
        QTransform transform;
        transform.translate(plot.left() + range.fraction * plot.width() / span, plot.bottom());
        transform.scale(plot.width() / span, -plot.height() / (high - low));
        transform.translate(0, -low);
        painter.setTransform(transform);
        painter.setOpacity(time->transitionOpacity());
        for (int channel : channels) {
            if (channel < 0 || channel >= store->count()) continue;
            QPen pen(store->channel(channel).color, 1.0);
            pen.setCosmetic(true);
            painter.setPen(pen);
            painter.drawPath(traces[channel].path);
        }
        painter.restore();
    }
    void wheelEvent(QWheelEvent *event) override
    {
        const double factor = std::pow(1.0015, -event->angleDelta().y());
        const auto plot = plotRect();
        if (plot.width() <= 0 || plot.height() <= 0) return;
        if (event->modifiers().testFlag(Qt::ControlModifier) || event->position().x() < plot.left()) {
            const double ratio = qBound(0.0, (plot.bottom() - event->position().y()) / plot.height(), 1.0);
            const double anchor = low + (high - low) * ratio;
            const double span = qBound(1e-12, (high - low) * factor, 1e30);
            low = anchor - span * ratio; high = low + span; automatic = false; update();
        } else time->zoomBy(factor, qBound(0.0, (event->position().x() - plot.left()) / plot.width(), 1.0));
        event->accept();
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) { QOpenGLWidget::mousePressEvent(event); return; }
        dragging = true; previous = event->position(); time->setPaused(true); event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!dragging) return;
        time->scrollByFrames((previous.x() - event->position().x()) * -double(time->size()) / qMax(1.0, plotRect().width()));
        previous = event->position(); event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *event) override { dragging = false; event->accept(); }
    void mouseDoubleClickEvent(QMouseEvent *event) override { automatic = true; update(); event->accept(); }
private:
    struct Trace {
        Binning::EnvelopeCache cache;
        qsizetype first = -1, count = -1;
        qint64 absolute = -1, total = -1;
        double binSize = 0;
        double minimum = std::numeric_limits<double>::infinity(), maximum = -minimum;
        std::vector<Binning::EnvelopePoint> points;
        QPainterPath path;
    };
    ChannelStore *store;
    TimeWindow *time;
    QTimer timer;
    std::map<int, Trace> traces;
    qint64 lastTotal = -1;
    bool dragging = false;
    QPointF previous;
};
#endif

DetailWaveformTile::DetailWaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent), m_store(store), m_window(window)
{
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (QGuiApplication::platformName() != QLatin1String("offscreen")
        && QGuiApplication::platformName() != QLatin1String("minimal")) {
        m_view = new DetailWaveformView(store, window, this);
        setContent(m_view);
        setTitleToolTip(tr("GPU 直接绘制；滚轮缩放时间轴，Ctrl + 滚轮或纵轴上滚轮缩放纵轴，双击恢复自动纵轴。"));
        return;
    }
#endif
    auto *label = new QLabel(tr("当前环境不支持直接 GPU 波形显示，请使用普通波形控件。"), this);
    label->setWordWrap(true); label->setAlignment(Qt::AlignCenter); setContent(label);
}

QJsonObject DetailWaveformTile::saveSettings() const
{
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (m_view) {
        QJsonArray channels;
        for (int channel : m_view->channels) channels.append(channel);
        return {{"channels", channels}, {"autoY", m_view->automatic}, {"low", m_view->low},
                {"high", m_view->high}, {"fps", m_view->fps}};
    }
#endif
    return m_saved;
}
void DetailWaveformTile::loadSettings(const QJsonObject &settings)
{
    m_saved = settings;
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (!m_view) return;
    m_view->channels.clear();
    for (const auto &value : settings.value("channels").toArray()) {
        const int channel = value.toInt(-1);
        if (channel >= 0 && channel < ChannelStore::kMaxChannels && !m_view->channels.contains(channel))
            m_view->channels.append(channel);
    }
    if (!settings.contains("channels")) m_view->channels = {0};
    m_view->automatic = settings.value("autoY").toBool(true);
    double low = settings.value("low").toDouble(-1), high = settings.value("high").toDouble(1);
    if (std::isfinite(low) && std::isfinite(high) && high > low && high - low >= 1e-12) {
        m_view->low = low; m_view->high = high;
    }
    m_view->fps = qBound(30, settings.value("fps").toInt(60), 120);
    m_view->restartTimer(); m_view->invalidate();
#endif
}
void DetailWaveformTile::channelRemoved(int index)
{
    auto settings = saveSettings(); QJsonArray channels;
    for (const auto &v : settings.value("channels").toArray()) {
        const int adjusted = afterRemoval(v.toInt(), index, -1);
        if (adjusted >= 0) channels.append(adjusted);
    }
    settings["channels"] = channels; loadSettings(settings);
}
void DetailWaveformTile::channelInserted(int index)
{
    auto settings = saveSettings(); QJsonArray channels;
    for (const auto &v : settings.value("channels").toArray()) channels.append(afterInsertion(v.toInt(), index));
    settings["channels"] = channels; loadSettings(settings);
}
void DetailWaveformTile::fillContextMenu(QMenu *menu)
{
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (!m_view) return;
    auto *channels = menu->addMenu(tr("通道"));
    for (int i = 0; i < m_store->count(); ++i) {
        auto *action = channels->addAction(m_store->channel(i).name);
        action->setCheckable(true); action->setChecked(m_view->channels.contains(i));
        connect(action, &QAction::toggled, this, [this, i](bool checked) {
            if (checked) m_view->channels.append(i); else m_view->channels.removeAll(i);
            m_view->invalidate();
        });
    }
    auto *automatic = menu->addAction(tr("自动纵轴"));
    automatic->setCheckable(true); automatic->setChecked(m_view->automatic);
    connect(automatic, &QAction::toggled, this, [this](bool checked) { m_view->automatic = checked; m_view->update(); });
    auto *pause = menu->addAction(m_window->isPaused() ? tr("继续") : tr("暂停"));
    connect(pause, &QAction::triggered, this, [this] { m_window->setPaused(!m_window->isPaused()); });
    auto *rates = menu->addMenu(tr("绘图帧率上限"));
    auto *group = new QActionGroup(rates);
    for (int rate : {30, 60, 90, 120}) {
        auto *action = rates->addAction(tr("%1 FPS").arg(rate)); group->addAction(action);
        action->setCheckable(true); action->setChecked(rate == m_view->fps);
        connect(action, &QAction::triggered, this, [this, rate] { m_view->fps = rate; m_view->restartTimer(); });
    }
#else
    Q_UNUSED(menu);
#endif
}

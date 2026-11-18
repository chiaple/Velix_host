#include "ui/detailwaveformtile.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "analysis/binning.h"
#include "ui/theme.h"
#include "ui/displayframeclock.h"
#include <QPointer>
#include <QScreen>
#include <QWindow>
#include <optional>
#include <QActionGroup>
#include <QGuiApplication>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QElapsedTimer>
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
#include <QOpenGLShaderProgram>
#include <QVector2D>
#include <QVector4D>
#include <memory>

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
            if (!isVisible()) return;
            if (screenSync && !displayClock && QGuiApplication::platformName() == QLatin1String("cocoa"))
                restartTimer();
            if (!needsFrame()) return;
            if (displayClock) {
                if (!displayClock->isPending()) displayClock->requestFrame();
            } else QOpenGLWidget::update();
        });
        QObject::connect(time, &TimeWindow::changed, this, [this] { requestVisualFrame(); });
        QObject::connect(time, &TimeWindow::transitionStep, this, [this] { requestVisualFrame(); });
        QObject::connect(store, &ChannelStore::channelsChanged, this, [this] { clearTraces(); requestVisualFrame(); });
        QObject::connect(store, &ChannelStore::dataCleared, this, [this] { clearTraces(); requestVisualFrame(); });
    }
    ~DetailWaveformView() override
    {
        if (displayClock) displayClock->unsubscribe(this);
        if (context()) disconnect(context(), nullptr, this, nullptr);
        releaseGL();
    }
    QList<int> channels{0};
    bool automatic = true;
    double low = -1, high = 1;
    int fps = 60;
    bool screenSync = true;
    void requestVisualFrame()
    {
        dirty = true;
        if (displayClock) displayClock->requestFrame();
        else QOpenGLWidget::update();
    }
    bool needsFrame() const
    {
        const double presentation = time->playbackPresentationEnd();
        return dirty || (!time->isPaused() && lastTotal != store->totalFrames())
            || time->isTransitioning() || time->isZooming() || time->isScrolling()
            || (std::isfinite(presentation) && (!std::isfinite(lastPresentation)
                || std::abs(presentation - lastPresentation) > 1e-6));
    }
    void invalidate() { clearTraces(); requestVisualFrame(); }
    void restartTimer()
    {
        if (displayClock) displayClock->unsubscribe(this);
        displayClock = nullptr;
        displayRange.reset();
        if (!isVisible()) return;
        if (screenSync && QGuiApplication::platformName() == QLatin1String("cocoa")) {
            displayClock = DisplayFrameClock::forWidget(this);
            if (displayClock) {
                displayClock->subscribe(this, [this](quint64 serial) {
                    if (!isVisible()) return false;
                    time->beginPresentationFrame(serial);
                    if (!needsFrame()) return false;
                    displayRange = time->currentRange();
                    lastTotal = store->totalFrames();
                    lastPresentation = time->playbackPresentationEnd();
                    dirty = false;
                    QOpenGLWidget::update();
                    return true;
                });
            }
        }
        // Cocoa 的定时器只在空闲后唤醒 display-link，不推进画面。
        const double rate = screenSync && screen() ? qMax(30.0, screen()->refreshRate()) : fps;
        timer.start(displayClock ? 8 : qMax(1, qRound(1000.0 / rate)));
        requestVisualFrame();
    }
protected:
    void showEvent(QShowEvent *event) override
    {
        QOpenGLWidget::showEvent(event);
        if (window()->windowHandle()) {
            disconnect(screenConnection);
            screenConnection = connect(window()->windowHandle(), &QWindow::screenChanged,
                                       this, [this] { restartTimer(); });
        }
        restartTimer();
    }
    void hideEvent(QHideEvent *event) override
    {
        timer.stop();
        if (displayClock) displayClock->unsubscribe(this);
        displayClock = nullptr; displayRange.reset();
        QOpenGLWidget::hideEvent(event);
    }
    void releaseGL()
    {
        if (!context()) return;
        makeCurrent();
        clearTraces();
        program.reset();
        doneCurrent();
    }
    void clearTraces()
    {
        // 删除 GL 对象必须使用自己的上下文；元数据变更来自普通 GUI 回调。
        if (context() && isValid()) {
            const bool current = QOpenGLContext::currentContext() == context();
            if (!current) makeCurrent();
            for (auto &entry : traces) if (entry.second.buffer)
                context()->functions()->glDeleteBuffers(1, &entry.second.buffer);
            if (!current) doneCurrent();
        }
        traces.clear();
    }
    void initializeGL() override
    {
        connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, [this] { releaseGL(); }, Qt::DirectConnection);
        program = std::make_unique<QOpenGLShaderProgram>();
        const char *vertex =
            "attribute vec2 position; uniform vec2 scale; uniform vec2 offset;"
            "void main() { gl_Position = vec4(position * scale + offset, 0.0, 1.0); }";
        const char *fragment =
            "#ifdef GL_ES\nprecision mediump float;\n#endif\n"
            "uniform vec4 color; void main() { gl_FragColor = color; }";
        if (!program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
            || !program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) || !program->link()) {
            qWarning().noquote() << tr("细节波形着色器初始化失败：%1").arg(program->log());
            program.reset();
        }
        frameClock.start();
        qInfo().noquote() << QStringLiteral("细节波形直接 GPU 绘制：%1")
            .arg(QString::fromLatin1(reinterpret_cast<const char *>(context()->functions()->glGetString(GL_RENDERER))));
    }
    QRectF plotRect() const { return QRectF(rect()).adjusted(60, 35, -16, -30); }
    void paintGL() override
    {
        // 不调用 toImage/grabFramebuffer/readPixels；QOpenGLWidget 的纹理由 Qt 直接合成。
        QElapsedTimer work; work.start();
        QPainter painter(this);
        painter.fillRect(rect(), Theme::color(QStringLiteral("plotBg")));
        const QRectF plot = plotRect();
        if (plot.width() < 2 || plot.height() < 2) return;
        const auto range = displayRange ? *displayRange : time->currentRange();
        if (!displayClock) {
            lastTotal = store->totalFrames(); lastPresentation = time->playbackPresentationEnd(); dirty = false;
        }
        const double span = qMax<qsizetype>(1, range.count - 1);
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
                // 缓存原始数据坐标顶点，不经过 QPainterPath 描边和细分。
                trace.vertices.clear();
                trace.vertices.reserve(points.size() * 4);
                bool started = false;
                Binning::EnvelopePoint previousPoint;
                for (const auto &point : points) {
                    if (!std::isfinite(point.value)) { started = false; continue; }
                    if (started) {
                        trace.vertices.insert(trace.vertices.end(), {float(previousPoint.offset), previousPoint.value,
                                                                     float(point.offset), point.value});
                    }
                    previousPoint = point; started = true;
                }
                trace.dirty = true;
                trace.minimum = std::numeric_limits<double>::infinity(); trace.maximum = -trace.minimum;
                for (const auto &point : points) if (std::isfinite(point.value)) {
                    trace.minimum = qMin(trace.minimum, double(point.value)); trace.maximum = qMax(trace.maximum, double(point.value));
                }
                trace.first = range.first; trace.count = range.count; trace.absolute = range.firstFrameNumber;
                trace.binSize = binSize; trace.total = lastTotal;
            }
            minimum = qMin(minimum, trace.minimum); maximum = qMax(maximum, trace.maximum);
        }
        const double prepareMs = work.nsecsElapsed() / 1e6;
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
                         (screenSync ? tr("GPU 直绘 · %1 点 · 跟随屏幕").arg(range.count)
                                     : tr("GPU 直绘 · %1 点 · %2 FPS 上限").arg(range.count).arg(fps)));
        if (range.count < 2 || channels.isEmpty()) {
            painter.drawText(plot, Qt::AlignCenter, tr("右键选择通道，连接后显示波形")); return;
        }
        if (!program) {
            painter.drawText(plot, Qt::AlignCenter, tr("GPU 初始化失败，请查看运行日志")); return;
        }
        painter.beginNativePainting();
        auto *gl = context()->functions();
        if (!context()->isOpenGLES()) gl->glEnable(GL_MULTISAMPLE);
        gl->glDisable(GL_DEPTH_TEST);
        gl->glDisable(GL_STENCIL_TEST);
        gl->glEnable(GL_BLEND);
        gl->glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        gl->glEnable(GL_SCISSOR_TEST);
        const double dpr = devicePixelRatioF();
        gl->glScissor(int(std::ceil(plot.left() * dpr)), int(std::ceil((height() - plot.bottom()) * dpr)),
                      int(std::floor(plot.width() * dpr)), int(std::floor(plot.height() * dpr)));
        gl->glLineWidth(float(dpr));
        program->bind();
        program->setUniformValue("scale", QVector2D(float(2 * plot.width() / (width() * span)),
                                                     float(2 * plot.height() / (height() * (high - low)))));
        program->setUniformValue("offset", QVector2D(float(2 * (plot.left() + range.fraction * plot.width() / span) / width() - 1),
            float(1 - 2 * plot.bottom() / height() - 2 * plot.height() * low / (height() * (high - low)))));
        const int attribute = program->attributeLocation("position");
        for (int channel : channels) {
            if (channel < 0 || channel >= store->count()) continue;
            auto &trace = traces[channel];
            if (trace.vertices.empty()) continue;
            if (!trace.buffer) gl->glGenBuffers(1, &trace.buffer);
            gl->glBindBuffer(GL_ARRAY_BUFFER, trace.buffer);
            if (trace.dirty) {
                // orphan 旧存储，避免等待上一帧 GPU 使用完成。
                gl->glBufferData(GL_ARRAY_BUFFER, int(trace.vertices.size() * sizeof(float)), trace.vertices.data(), GL_STREAM_DRAW);
                trace.dirty = false;
                ++uploads;
                setProperty("gpuVertexUploads", uploads);
            }
            const QColor color = store->channel(channel).color;
            program->setUniformValue("color", QVector4D(color.redF(), color.greenF(), color.blueF(),
                                                        color.alphaF() * time->transitionOpacity()));
            program->enableAttributeArray(attribute);
            program->setAttributeBuffer(attribute, GL_FLOAT, 0, 2);
            gl->glDrawArrays(GL_LINES, 0, int(trace.vertices.size() / 2));
        }
        program->disableAttributeArray(attribute);
        gl->glBindBuffer(GL_ARRAY_BUFFER, 0);
        program->release();
        gl->glDisable(GL_SCISSOR_TEST);
        gl->glLineWidth(1);
        painter.endNativePainting();
        painter.end();
        const double elapsed = work.nsecsElapsed() / 1e6;
        if (elapsed >= 25 && frameClock.elapsed() - lastSlowLog >= 10000) {
            lastSlowLog = frameClock.elapsed();
            const QString message = tr("细节波形慢帧：CPU 提交 %1 ms · 数据准备 %2 ms · 窗口 %3 点 × %4 通道")
                .arg(elapsed, 0, 'f', 1).arg(prepareMs, 0, 'f', 1).arg(range.count).arg(channels.size());
            QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
        }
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
            low = anchor - span * ratio; high = low + span; automatic = false; requestVisualFrame();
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
    void mouseDoubleClickEvent(QMouseEvent *event) override { automatic = true; requestVisualFrame(); event->accept(); }
private:
    struct Trace {
        Binning::EnvelopeCache cache;
        qsizetype first = -1, count = -1;
        qint64 absolute = -1, total = -1;
        double binSize = 0;
        double minimum = std::numeric_limits<double>::infinity(), maximum = -minimum;
        std::vector<float> vertices;
        GLuint buffer = 0;
        bool dirty = true;
    };
    std::unique_ptr<QOpenGLShaderProgram> program;
    QElapsedTimer frameClock;
    qint64 lastSlowLog = -10000;
    quint64 uploads = 0;
    ChannelStore *store;
    TimeWindow *time;
    QTimer timer;
    QPointer<DisplayFrameClock> displayClock;
    QMetaObject::Connection screenConnection;
    std::optional<TimeWindow::Range> displayRange;
    bool dirty = true;
    double lastPresentation = std::numeric_limits<double>::quiet_NaN();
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
                {"high", m_view->high}, {"fps", m_view->fps}, {"screenSync", m_view->screenSync}};
    }
#endif
    return m_saved;
}
void DetailWaveformTile::loadSettings(const QJsonObject &settings)
{
    m_saved = settings;
    // 旧版默认 60 FPS 的实验布局升级为屏幕同步；非默认限帧保留。
    const bool sync = settings.value("screenSync").toBool(settings.value("fps").toInt(60) == 60);
    m_saved["screenSync"] = sync;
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
    m_view->screenSync = sync;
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
    connect(automatic, &QAction::toggled, this, [this](bool checked) { m_view->automatic = checked; m_view->requestVisualFrame(); });
    auto *pause = menu->addAction(m_window->isPaused() ? tr("继续") : tr("暂停"));
    connect(pause, &QAction::triggered, this, [this] { m_window->setPaused(!m_window->isPaused()); });
    auto *rates = menu->addMenu(tr("绘图帧率上限"));
    auto *group = new QActionGroup(rates);
    auto *sync = rates->addAction(tr("跟随屏幕（推荐）"));
    group->addAction(sync); sync->setCheckable(true); sync->setChecked(m_view->screenSync);
    connect(sync, &QAction::triggered, this, [this] { m_view->screenSync = true; m_view->restartTimer(); });
    for (int rate : {30, 60, 90, 120}) {
        auto *action = rates->addAction(tr("%1 FPS").arg(rate)); group->addAction(action);
        action->setCheckable(true); action->setChecked(!m_view->screenSync && rate == m_view->fps);
        connect(action, &QAction::triggered, this, [this, rate] { m_view->screenSync = false; m_view->fps = rate; m_view->restartTimer(); });
    }
#else
    Q_UNUSED(menu);
#endif
}

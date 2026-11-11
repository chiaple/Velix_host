#include "ui/halotile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRadialGradient>
#include <QScreen>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/helptext.h"
#include "ui/theme.h"

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSqrt2 = 1.4142135623730951;
constexpr double kSlowHz = 0.35;  // 慢放时矢量画面上一秒转多少圈
const char *const kPhaseNames[] = {"A", "B", "C"};

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(float(std::clamp(alpha, 0.0, 1.0)));
    return color;
}

QColor mix(const QColor &a, const QColor &b, double t)
{
    return QColor::fromRgbF(float(a.redF() * (1 - t) + b.redF() * t), float(a.greenF() * (1 - t) + b.greenF() * t),
                            float(a.blueF() * (1 - t) + b.blueF() * t));
}

// 固定种子的随机数：同一个种子每次画出来一样，光丝、粒子不会每帧乱跳
class Random
{
public:
    explicit Random(quint32 seed) : m_state(seed * 2654435761u + 0x9e3779b9u) { next(); }
    double next()
    {
        m_state ^= m_state << 13;
        m_state ^= m_state >> 17;
        m_state ^= m_state << 5;
        return double(m_state) / 4294967296.0;
    }

private:
    quint32 m_state;
};

// 忽快忽慢的节拍时钟：总体往前走，有时冲一下、有时几乎停住(导数最小 0.2，不会倒着走)
double beat(double seconds)
{
    return seconds + 0.35 * std::sin(seconds * 1.3) / 1.3 + 0.15 * std::sin(seconds * 3.1 + 1.0) / 3.1;
}

// 画面角度(度，数学方向：0° 朝右、逆时针为正)上离圆心 r 的点
QPointF polar(const QPointF &centre, double degrees, double r)
{
    const double rad = degrees * kPi / 180.0;
    return {centre.x() + r * std::cos(rad), centre.y() - r * std::sin(rad)};
}

// 矢量在画面上的角度：α 朝 A 相(上)，B、C 相在左下、右下(见 vectorPoint)
double screenAngle(const ThreePhase::Vector &v)
{
    return std::atan2(v.alpha, -v.beta) * 180.0 / kPi;
}

double angleDistance(double a, double b)
{
    return std::abs(std::remainder(a - b, 360.0));
}

// 一批线按「颜色、亮度、粗细」分组，同一组一次画完。几百根线每根换一次画笔太慢(全屏一帧几十毫秒)，
// 亮度分 8 档、粗细分 3 档，看不出差别
class LineBatch
{
public:
    void add(int color, double alpha, double width, const QLineF &segment)
    {
        const int level = std::clamp(int(alpha * 8.0 + 0.5), 0, 8);
        if (level == 0)
            return;
        const int thickness = width < 1.0 ? 0 : width < 1.8 ? 1 : 2;
        m_lines[(color * 9 + level) * 3 + thickness].append(segment);
    }
    void draw(QPainter &painter, const QColor *colors, Qt::PenCapStyle cap = Qt::FlatCap)
    {
        static const double widths[] = {0.7, 1.3, 2.2};
        for (auto it = m_lines.cbegin(); it != m_lines.cend(); ++it) {
            const int thickness = it->first % 3;
            const int level = it->first / 3 % 9;
            const int color = it->first / 27;
            painter.setPen(QPen(withAlpha(colors[color], level / 8.0), widths[thickness], Qt::SolidLine, cap));
            painter.drawLines(it->second);
        }
        m_lines.clear();
    }

private:
    std::map<int, QVector<QLineF>> m_lines;
};

// 发光的线：先画几道又宽又淡的，最后画一道实的
void glowLine(QPainter &painter, const QPointF &from, const QPointF &to, const QColor &color, double width,
              double strength)
{
    for (int layer = 3; layer >= 1; --layer) {
        painter.setPen(QPen(withAlpha(color, 0.09 * strength), width + layer * 4.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(from, to);
    }
    painter.setPen(QPen(withAlpha(color, strength), width, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(from, to);
}

// 环带上的一块小面板，画在已经转好的坐标里：rect 的上边朝外
struct Panel
{
    QRectF rect;
    int kind = 0;
    int phase = 0;
    double light = 1.0;  // 0 ~ 1：矢量指着的那几块更亮
};

struct PanelData
{
    const std::vector<float> *samples = nullptr;
    double rms = 0.0;
    double peak = 0.0;
    double scale = 1.0;
    double deviation = 0.0;  // 这一相有效值比三相平均高 / 低多少(比例)
    QString name;
    QColor color;  // 这一相的颜色
    QColor line;
    QColor dim;
    QFont font;
};

// 从样本里按比例取第 j / n 个(面板宽度比样本少时跳着取)
float sampleAt(const std::vector<float> &samples, int j, int n)
{
    if (samples.empty())
        return 0.0f;
    const size_t index = std::min(samples.size() - 1, size_t(double(j) / std::max(1, n - 1) * double(samples.size() - 1)));
    const float v = samples[index];
    return std::isfinite(v) ? v : 0.0f;
}

void drawPanel(QPainter &painter, const Panel &panel, const PanelData &data)
{
    const QRectF r = panel.rect;
    const double light = panel.light;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(data.dim, 0.35 + 0.5 * light), 0.8));
    painter.drawRect(r);
    // 左上角一个小折角，像 HUD 的面板
    painter.setPen(QPen(withAlpha(data.line, 0.3 + 0.6 * light), 1.0));
    painter.drawLine(r.topLeft(), r.topLeft() + QPointF(std::min(6.0, r.width() / 4), 0));
    painter.drawLine(r.topLeft(), r.topLeft() + QPointF(0, std::min(6.0, r.height() / 3)));

    const QRectF in = r.adjusted(3, 3, -3, -3);
    if (in.width() < 6 || in.height() < 6 || !data.samples)
        return;
    const std::vector<float> &samples = *data.samples;
    const double alpha = 0.25 + 0.75 * light;
    switch (panel.kind) {
    case 0: {  // 这一相的波形
        const int n = std::max(8, int(in.width() / 1.5));
        QPolygonF wave;
        wave.reserve(n);
        for (int j = 0; j < n; ++j) {
            const double v = std::clamp(double(sampleAt(samples, j, n)) / data.scale, -1.0, 1.0);
            wave << QPointF(in.left() + in.width() * j / (n - 1), in.center().y() - v * in.height() / 2);
        }
        painter.setPen(QPen(withAlpha(data.dim, 0.5 * alpha), 0.6, Qt::DotLine));
        painter.drawLine(QPointF(in.left(), in.center().y()), QPointF(in.right(), in.center().y()));
        painter.setPen(QPen(withAlpha(data.color, alpha), 1.0));
        painter.drawPolyline(wave);
        break;
    }
    case 1: {  // 数字：有效值、峰值、偏差
        painter.setFont(data.font);
        const QFontMetricsF metrics(data.font);
        const QStringList lines{QStringLiteral("%1 RMS %2").arg(data.name, QString::number(data.rms, 'f', 2)),
                                QStringLiteral("PK %1").arg(data.peak, 0, 'f', 2),
                                QStringLiteral("Δ %1%2%").arg(data.deviation >= 0 ? "+" : "").arg(data.deviation * 100, 0, 'f', 1)};
        double y = in.top() + metrics.ascent();
        for (int i = 0; i < lines.size() && y <= in.bottom() + 1; ++i) {
            painter.setPen(withAlpha(i == 0 ? data.line : data.dim.lighter(150), alpha));
            painter.drawText(QPointF(in.left(), y), metrics.elidedText(lines[i], Qt::ElideRight, in.width()));
            y += metrics.height();
        }
        break;
    }
    case 2: {  // 幅值分布：-满量程 ~ +满量程 分成几格，每格多少个点
        const int bins = std::clamp(int(in.width() / 4), 6, 24);
        std::vector<int> counts(size_t(bins), 0);
        for (float v : samples) {
            if (!std::isfinite(v))
                continue;
            const int bin = std::clamp(int((double(v) / data.scale + 1.0) / 2.0 * bins), 0, bins - 1);
            ++counts[size_t(bin)];
        }
        const int most = std::max(1, *std::max_element(counts.begin(), counts.end()));
        const double w = in.width() / bins;
        painter.setPen(Qt::NoPen);
        for (int i = 0; i < bins; ++i) {
            const double h = in.height() * counts[size_t(i)] / most;
            painter.setBrush(withAlpha(i == bins / 2 ? data.color : data.line, alpha * (0.35 + 0.5 * counts[size_t(i)] / most)));
            painter.drawRect(QRectF(in.left() + i * w + 0.5, in.bottom() - h, std::max(1.0, w - 1.2), h));
        }
        break;
    }
    case 3: {  // 电平格子：每列是一个采样，亮几格 = 多大
        const int columns = std::max(3, int(in.width() / 4.5));
        const int rows = std::max(2, int(in.height() / 4.5));
        const double cw = in.width() / columns, ch = in.height() / rows;
        painter.setPen(Qt::NoPen);
        for (int j = 0; j < columns; ++j) {
            const double level = std::abs(double(sampleAt(samples, j, columns))) / data.scale;
            const int lit = int(std::round(level * rows));
            for (int k = 0; k < rows; ++k) {
                const bool on = k < lit;
                painter.setBrush(on ? withAlpha(data.color, alpha * 0.9) : withAlpha(data.dim, 0.25 * alpha));
                painter.drawRect(QRectF(in.left() + j * cw, in.bottom() - (k + 1) * ch, cw - 1.2, ch - 1.2));
            }
        }
        break;
    }
    default: {  // 「代码行」：每行长短是一个采样的大小
        const int rows = std::max(2, int(in.height() / 3.2));
        const double rh = in.height() / rows;
        painter.setPen(Qt::NoPen);
        for (int k = 0; k < rows; ++k) {
            const double level = std::abs(double(sampleAt(samples, k * 3, rows * 3))) / data.scale;
            const double length = in.width() * (0.12 + 0.88 * std::min(level, 1.0));
            painter.setBrush(withAlpha(k % 4 == 0 ? data.color : data.line, alpha * (k % 4 == 0 ? 0.8 : 0.45)));
            const double split = (k % 3 == 1) ? length * 0.35 : length;
            painter.drawRect(QRectF(in.left(), in.top() + k * rh, split, std::max(1.0, rh * 0.45)));
            if (split < length)
                painter.drawRect(QRectF(in.left() + split + 3, in.top() + k * rh, length - split - 3, std::max(1.0, rh * 0.45)));
        }
        break;
    }
    }
}
} // namespace

// ---------- 画面 ----------

HaloView::HaloView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
    , m_meter(meter)
{
    setMinimumSize(160, 160);
    setFocusPolicy(Qt::ClickFocus);
    m_clock.start();
    m_staleClock.start();
    // 约 30 次 / 秒重画：矢量转、光丝换批、报警闪、没数据时变暗都要动起来
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            update();
    });
    // 60 次 / 秒：30 次时矢量转动、光丝流动看得出一顿一顿
    timer->setTimerType(Qt::PreciseTimer);
    timer->start(16);
}

void HaloView::copySettings(const HaloView *other)
{
    std::copy(std::begin(other->channels), std::end(other->channels), std::begin(channels));
    windowFrames = other->windowFrames;
    fullScale = other->fullScale;
    warnRms = other->warnRms;
    slowMotion = other->slowMotion;
}

double HaloView::sampleRate() const
{
    if (m_window->hasFrameInterval())
        return 1e6 / m_window->frameIntervalUs();
    return m_meter ? m_meter->rate() : 0.0;
}

bool HaloView::collect(std::vector<float> samples[3]) const
{
    for (int channel : channels) {
        if (channel < 0 || channel >= m_store->count())
            return false;
    }
    // 跟波形同一个时间窗口：取它画面最右边往前 windowFrames 帧(暂停、往回翻时也是那一刻)
    const TimeWindow::Range range = m_window->currentRange();
    const qsizetype end = range.first + range.count;
    const qsizetype count = std::min<qsizetype>(end, windowFrames);
    if (count < 2)
        return false;
    for (int p = 0; p < 3; ++p) {
        samples[p].clear();
        samples[p].reserve(size_t(count));
        m_store->channel(channels[p]).samples.forEach(end - count, count, [&](float v) { samples[p].push_back(v); });
    }
    return true;
}

ThreePhase::Result HaloView::analyze() const
{
    std::vector<float> samples[3];
    if (!collect(samples))
        return {};
    return ThreePhase::analyze(samples[0], samples[1], samples[2], sampleRate());
}

void HaloView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (isWindow())
        close();
    else
        emit fullScreenRequested();
    event->accept();
}

void HaloView::keyPressEvent(QKeyEvent *event)
{
    if (isWindow() && (event->key() == Qt::Key_Escape || event->key() == Qt::Key_F)) {
        close();
        return;
    }
    QWidget::keyPressEvent(event);
}

void HaloView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor bg = Theme::color(QStringLiteral("haloBg"));
    const QColor line = Theme::color(QStringLiteral("haloLine"));
    const QColor dim = Theme::color(QStringLiteral("haloDim"));
    const QColor glow = Theme::color(QStringLiteral("haloGlow"));
    const QColor danger = Theme::color(QStringLiteral("danger"));
    painter.setPen(Qt::NoPen);
    painter.setBrush(bg);
    if (isWindow())
        painter.drawRect(rect());
    else
        painter.drawRoundedRect(QRectF(rect()), 6, 6);

    std::vector<float> samples[3];
    const bool hasData = collect(samples);
    const ThreePhase::Result result =
        hasData ? ThreePhase::analyze(samples[0], samples[1], samples[2], sampleRate()) : ThreePhase::Result{};

    // 版面：底下一条放数字，上面是光环。光束会伸出去被边裁掉，故意的
    const double hud = std::clamp(height() * 0.13, 34.0, 72.0);
    const double art = height() - hud;
    const QPointF centre(width() / 2.0, art / 2.0 + (isWindow() ? 0.0 : 8.0));
    const double radius = std::min(width() * 0.5, art * 0.5) * (isWindow() ? 0.70 : 0.62);
    if (radius < 24)
        return;
    const double outer = radius, inner = radius * 0.77;

    const double seconds = double(m_clock.elapsed()) / 1000.0;
    const double tick = beat(seconds);
    // 数据停了：1 秒后开始慢慢变暗，最暗到 35%(还看得出最后的样子)
    const qint64 total = m_store->totalFrames();
    if (total != m_lastTotal || m_window->isPaused()) {
        m_lastTotal = total;
        m_staleClock.restart();
    }
    const double fade = std::clamp(1.0 - (double(m_staleClock.elapsed()) - 1000.0) / 2000.0, 0.35, 1.0);
    const bool live = result.count > 0;

    // 量程：手动的，或者往最近的峰值慢慢靠(自动)
    double peak = 0.0;
    double peaks[3] = {0, 0, 0};
    for (int p = 0; p < 3 && live; ++p) {
        for (float v : samples[p]) {
            if (std::isfinite(v))
                peaks[p] = std::max(peaks[p], double(std::abs(v)));
        }
        peak = std::max(peak, peaks[p]);
    }
    if (live) {
        m_autoScale = m_autoScale <= 0.0 ? peak : m_autoScale + (peak - m_autoScale) * 0.08;
    }
    const double scale = fullScale > 0.0 ? fullScale : std::max(m_autoScale * 1.1, 1e-9);

    // 画哪一刻的矢量：慢放时从最近一圈里挑角度对得上的点(频闪)，不然就是最新一帧
    ThreePhase::Vector shown = result.latest;
    if (live && slowMotion && result.frequency != 0.0) {
        const double target = (result.frequency > 0 ? 1.0 : -1.0) * seconds * kSlowHz * 2.0 * kPi;
        const double rate = sampleRate();
        const size_t cycle = size_t(std::clamp(rate / std::abs(result.frequency) * 1.2, 4.0, 1e6));
        shown = ThreePhase::atAngle(result.trail, target, cycle);  // 在采样点之间插值，连续地转
    }
    const std::array<double, 3> instant = ThreePhase::inverseClarke(shown);
    const double shownAngle = screenAngle(shown);
    const double shownLength = std::hypot(shown.alpha, shown.beta);

    // 每相的颜色：通道颜色往光丝的颜色靠一点，整体是偏白的科幻风，又分得出三相
    QColor phaseColor[3];
    bool alarm[3] = {false, false, false};
    const double pulse = 0.6 + 0.4 * std::sin(seconds * 2.0 * kPi * 2.0);
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    for (int p = 0; p < 3; ++p) {
        const bool exists = channels[p] >= 0 && channels[p] < m_store->count();
        alarm[p] = live && warnRms > 0.0 && result.rms[p] > warnRms;
        phaseColor[p] = alarm[p] ? danger : exists ? mix(m_store->channel(channels[p]).color, line, 0.25) : dim;
    }

    // ---- 1. 环里：粒子场、弦线 ----
    const double energy = live ? std::clamp(shownLength / scale, 0.0, 1.2) : 0.15;
    {
        Random random(7);
        painter.setBrush(Qt::NoBrush);
        LineBatch batch;
        const QColor colors[] = {line, glow};
        // 弦线：环里随便连的细线，很淡，像背景的纹理
        for (int i = 0; i < 46; ++i) {
            const double a1 = random.next() * 360.0 + tick * 3.0;
            const double a2 = a1 + 60.0 + random.next() * 200.0;
            batch.add(0, (0.025 + 0.04 * random.next()) * fade, 0.6,
                      QLineF(polar(centre, a1, inner * 0.97), polar(centre, a2, inner * 0.97)));
        }
        // 粒子：一小段一小段的，跟着矢量的转向漂，矢量越大越亮
        const double direction = result.frequency >= 0 ? 1.0 : -1.0;
        const int count = int(std::clamp(radius * 1.4, 90.0, 420.0));
        for (int i = 0; i < count; ++i) {
            const double r = inner * 0.94 * std::sqrt(random.next());
            const double speed = 4.0 + 16.0 * random.next();
            const double angle = random.next() * 360.0 + direction * tick * speed * (0.4 + energy);
            const double length = 2.0 + 9.0 * random.next();
            const QPointF from = polar(centre, angle, r);
            const QPointF to = polar(centre, angle + direction * length / std::max(r, 1.0) * 180.0 / kPi, r);
            const double near = 1.0 - std::min(1.0, angleDistance(angle, shownAngle) / 90.0);
            batch.add(near > 0.6 ? 1 : 0, (0.05 + 0.25 * random.next()) * (0.4 + 0.6 * energy) * (0.6 + 0.6 * near) * fade,
                      0.8, QLineF(from, to));
        }
        batch.draw(painter, colors);
    }

    // ---- 2. 余辉：三相平衡是正圆 ----
    auto vectorPoint = [&](const ThreePhase::Vector &v) {
        const double r = inner * 0.92 / scale;
        return QPointF(centre.x() - v.beta * r, centre.y() - v.alpha * r);
    };
    if (live && result.trail.size() > 1) {
        // 一圈只有十几二十个点时直接连是多边形：每段从前一段的中点经过这个点弯到下一段的中点，画成平滑的曲线
        // 只画最近两圈：周期信号前面几圈跟这两圈叠在一起，形状一样，画了白费时间(全屏时余辉占了一大半时间)。
        // 分成 12 截，越新越亮越粗，每截一条路径一次画完
        const double rate = sampleRate();
        const size_t keep = result.frequency != 0.0 && rate > 0.0
                                ? size_t(std::clamp(2.0 * rate / std::abs(result.frequency) + 2.0, 8.0, 1e9))
                                : result.trail.size();
        const std::vector<ThreePhase::Vector> recent(
            result.trail.end() - std::ptrdiff_t(std::min(keep, result.trail.size())), result.trail.end());
        const size_t points = recent.size();
        painter.setBrush(Qt::NoBrush);
        constexpr int kChunks = 12;
        for (int chunk = 0; chunk < kChunks; ++chunk) {
            const size_t from = std::max<size_t>(1, points * size_t(chunk) / kChunks);
            const size_t to = std::min(points - 1, points * size_t(chunk + 1) / kChunks + 1);
            if (from >= to)
                continue;
            QPainterPath path((vectorPoint(recent[from - 1]) + vectorPoint(recent[from])) / 2.0);
            for (size_t i = from; i < to; ++i) {
                const QPointF here = vectorPoint(recent[i]);
                path.quadTo(here, (here + vectorPoint(recent[i + 1])) / 2.0);
            }
            const double age = double(chunk + 1) / kChunks;
            painter.setPen(QPen(withAlpha(glow, fade * (0.04 + 0.55 * age * age)), 1.0 + 1.2 * age, Qt::SolidLine,
                                Qt::RoundCap));
            painter.drawPath(path);
        }
    }

    // 环带小面板画的那一段：像示波器触发一样，从矢量最近一次正着过 0° 的地方开始取两个周期，
    // 新数据进来时波形不会左右跳(不知道频率时就取最新的一段)
    std::vector<float> steady[3];
    if (live) {
        const size_t n = result.trail.size();
        const double rate = sampleRate();
        const size_t span = result.frequency != 0.0 && rate > 0.0
                                ? std::clamp<size_t>(size_t(2.0 * rate / std::abs(result.frequency)), 8, n)
                                : n;
        size_t begin = n - span;
        const double direction = result.frequency < 0 ? -1.0 : 1.0;
        for (size_t i = n - span; i >= 1 && span < n; --i) {
            const double before = direction * std::atan2(result.trail[i - 1].beta, result.trail[i - 1].alpha);
            const double after = direction * std::atan2(result.trail[i].beta, result.trail[i].alpha);
            if (before < 0.0 && after >= 0.0 && after - before < kPi) {
                begin = i;
                break;
            }
        }
        // trail 只有三相都有数的帧，samples 里还有空值：按同样的规则挑出来，下标就对得上
        for (int p = 0; p < 3; ++p)
            steady[p].reserve(span);
        size_t index = 0;
        for (size_t i = 0; i < samples[0].size() && index < begin + span; ++i) {
            if (!std::isfinite(samples[0][i]) || !std::isfinite(samples[1][i]) || !std::isfinite(samples[2][i]))
                continue;
            if (index++ >= begin) {
                for (int p = 0; p < 3; ++p)
                    steady[p].push_back(samples[p][i]);
            }
        }
    }

    // ---- 3. 环带：三段小面板 ----
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(withAlpha(dim, 0.9 * fade), 1.0));
    painter.drawEllipse(centre, outer, outer);
    painter.drawEllipse(centre, inner, inner);
    mono.setPixelSize(std::clamp(int(radius * 0.05), 7, 13));
    const double bandPad = std::max(2.0, radius * 0.012);
    const double sectorSpan = 108.0;
    const int cells = radius > 150 ? 6 : radius > 80 ? 5 : 4;
    const double cellSpan = sectorSpan / cells;
    for (int p = 0; p < 3; ++p) {
        PanelData data;
        data.samples = live ? &steady[p] : nullptr;
        data.rms = result.rms[p];
        data.peak = peaks[p];
        data.scale = scale;
        const double mean = (result.rms[0] + result.rms[1] + result.rms[2]) / 3.0;
        data.deviation = mean > 0 ? result.rms[p] / mean - 1.0 : 0.0;
        data.name = QString::fromLatin1(kPhaseNames[p]);
        data.color = phaseColor[p];
        data.line = line;
        data.dim = dim;
        data.font = mono;
        const double axis = 90.0 + p * 120.0;
        for (int k = 0; k < cells; ++k) {
            const double mid = axis - sectorSpan / 2 + cellSpan * (k + 0.5);
            const double arcWidth = (outer + inner) / 2.0 * cellSpan * kPi / 180.0 - bandPad * 2;
            Panel panel;
            // 下半圈的面板转 180°，里面的字是正的(面板的上边朝里)
            const bool bottomHalf = std::sin(mid * kPi / 180.0) < -0.05;
            panel.rect = bottomHalf ? QRectF(-arcWidth / 2, inner + bandPad, arcWidth, outer - inner - bandPad * 2)
                                    : QRectF(-arcWidth / 2, -outer + bandPad, arcWidth, outer - inner - bandPad * 2);
            panel.kind = (k + p * 2) % 5;
            panel.phase = p;
            const double spot = live ? std::max(0.0, 1.0 - angleDistance(mid, shownAngle) / 40.0) : 0.0;
            panel.light = std::clamp((0.35 + 0.65 * spot) * fade * (alarm[p] ? pulse : 1.0), 0.0, 1.0);
            painter.save();
            painter.translate(centre);
            painter.rotate(90.0 - mid + (bottomHalf ? 180.0 : 0.0));
            drawPanel(painter, panel, data);
            painter.restore();
        }
        // 相名字：在环带里面靠近这一相的轴
        painter.setFont(mono);
        painter.setPen(withAlpha(phaseColor[p], 0.9 * fade));
        const QPointF label = polar(centre, axis, inner - mono.pixelSize() * 1.2);
        painter.drawText(QRectF(label.x() - 20, label.y() - 10, 40, 20), Qt::AlignCenter,
                         QString::fromLatin1(kPhaseNames[p]));
    }

    // ---- 4. 刻度圈：外圈顺着转、里圈反着转，跟着节拍忽快忽慢 ----
    {
        LineBatch batch;
        const QColor colors[] = {line, dim};
        for (int i = 0; i < 180; ++i) {
            const double angle = i * 2.0 + tick * 6.0;
            const double length = i % 15 == 0 ? 9.0 : i % 5 == 0 ? 5.0 : 2.5;
            batch.add(i % 15 == 0 ? 0 : 1, (i % 15 == 0 ? 0.6 : 0.8) * fade, 1.0,
                      QLineF(polar(centre, angle, outer + 4), polar(centre, angle, outer + 4 + length)));
        }
        for (int i = 0; i < 120; ++i) {
            const double angle = i * 3.0 - tick * 4.0;
            batch.add(1, 0.7 * fade, 1.0,
                      QLineF(polar(centre, angle, inner - 3), polar(centre, angle, inner - (i % 10 == 0 ? 8 : 5))));
        }
        batch.draw(painter, colors);
    }

    // ---- 5. 光束：每相一束光丝，长短亮暗跟瞬时值 ----
    for (int p = 0; p < 3 && live; ++p) {
        const double axis = 90.0 + p * 120.0;
        const double level = std::clamp(std::abs(instant[p]) / scale, 0.0, 1.2);
        const double strength = fade * (alarm[p] ? pulse : 1.0);
        if (level < 0.02)
            continue;
        // 底下一层光晕
        const double reach = outer + radius * 1.05 * level;
        QRadialGradient halo(centre, reach);
        halo.setColorAt(outer / reach, withAlpha(mix(phaseColor[p], glow, 0.4), 0.26 * level * strength));
        halo.setColorAt(1.0, withAlpha(phaseColor[p], 0.0));
        QPainterPath wedge;
        wedge.moveTo(polar(centre, axis - 16, outer));
        wedge.arcTo(QRectF(centre.x() - reach, centre.y() - reach, 2 * reach, 2 * reach), axis - 16, 32);
        wedge.arcTo(QRectF(centre.x() - outer, centre.y() - outer, 2 * outer, 2 * outer), axis + 16, -32);
        wedge.closeSubpath();
        painter.setPen(Qt::NoPen);
        painter.setBrush(halo);
        painter.drawPath(wedge);
        // 光丝：每根的方向、粗细、颜色固定，长短和亮暗按各自的快慢连续地起伏；
        // 三成是虚线，一段段往外流。都跟着连续的时间走，不会一跳一跳
        const int count = int(std::clamp(50 + radius * 0.45, 60.0, 180.0));
        Random random(101 + quint32(p) * 31);
        LineBatch batch;
        const QColor colors[] = {line, phaseColor[p], glow};
        for (int i = 0; i < count; ++i) {
            const double spread = (random.next() + random.next() + random.next() - 1.5) / 1.5;  // 中间多两边少
            const double angle = axis + spread * 20.0;
            const double falloff = 1.0 - std::abs(spread) * 0.65;
            const double r4 = random.next();
            const double wobble = 0.65 + 0.35 * std::sin(seconds * (1.2 + 3.0 * random.next()) + 6.28 * random.next());
            const double flicker = 0.6 + 0.4 * std::sin(seconds * (1.5 + 4.0 * random.next()) + 6.28 * random.next());
            const double length = radius * (0.05 + 1.0 * r4 * r4) * level * falloff * wobble;
            const double start = outer + 14 + random.next() * radius * 0.05;
            const double width = 0.5 + 1.8 * std::pow(random.next(), 3);
            const double pick = random.next();
            const int color = pick < 0.55 ? 0 : pick < 0.85 ? 1 : 2;
            const double alpha = (0.15 + 0.75 * random.next()) * flicker * std::min(1.0, 0.35 + level) * strength;
            const bool dashed = random.next() < 0.3;
            const double flow = seconds * (0.25 + 0.6 * random.next());
            if (length < 1.5)
                continue;
            if (!dashed) {
                batch.add(color, alpha, width, QLineF(polar(centre, angle, start), polar(centre, angle, start + length)));
                continue;
            }
            const double offset = flow - std::floor(flow);  // 0 ~ 1，一直往外走
            for (int piece = -1; piece < 3; ++piece) {
                const double a = std::max(0.0, (piece + offset) / 3.0) * length;
                const double b = std::min(1.0, (piece + offset + 0.55) / 3.0) * length;
                if (b > a + 0.5)
                    batch.add(color, alpha, width, QLineF(polar(centre, angle, start + a), polar(centre, angle, start + b)));
            }
        }
        batch.draw(painter, colors);
        // 正中一道最亮的，和贴在环上的根
        glowLine(painter, polar(centre, axis, outer + 14), polar(centre, axis, outer + 14 + radius * 0.9 * level),
                 mix(line, phaseColor[p], 0.3), 1.5 + 2.0 * level, strength * std::min(1.0, level + 0.2));
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(withAlpha(phaseColor[p], (0.3 + 0.7 * std::min(level, 1.0)) * strength), 3.0,
                            Qt::SolidLine, Qt::FlatCap));
        const QRectF ring(centre.x() - outer - 1.5, centre.y() - outer - 1.5, 2 * outer + 3, 2 * outer + 3);
        painter.drawArc(ring, int((axis - 9) * 16), int(18 * 16));
    }

    // ---- 6. 矢量：中间的一根光，指着环带上亮的那几块 ----
    if (live) {
        const QPointF tip = vectorPoint(shown);
        painter.setPen(QPen(withAlpha(glow, 0.35 * fade), 1.0, Qt::DashLine));
        painter.drawLine(tip, polar(centre, shownAngle, inner - 3));
        glowLine(painter, centre, tip, glow, 2.2, fade);
        painter.setPen(Qt::NoPen);
        painter.setBrush(withAlpha(glow, 0.25 * fade));
        painter.drawEllipse(tip, 8.0, 8.0);
        painter.setBrush(withAlpha(line, fade));
        painter.drawEllipse(tip, 3.0, 3.0);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(line, 0.8 * fade));
    painter.drawEllipse(centre, 2.2, 2.2);

    // ---- 7. 扫描线 ----
    for (int y = 0; y < int(art); y += 3)
        painter.fillRect(QRectF(0, y, width(), 1), withAlpha(bg, 0.32));

    // ---- 8. 底下的数字 ----
    QLinearGradient shade(0, art - 24, 0, art);
    shade.setColorAt(0, withAlpha(bg, 0.0));
    shade.setColorAt(1, withAlpha(bg, 0.92));
    painter.fillRect(QRectF(0, art - 24, width(), 24), shade);
    painter.fillRect(QRectF(0, art, width(), hud), withAlpha(bg, 0.92));
    painter.setPen(QPen(withAlpha(dim, 0.6), 1.0));
    painter.drawLine(QPointF(10, art), QPointF(width() - 10, art));

    struct Stat
    {
        QString label, value;
        double ratio;  // 下面细条占多少
        QColor color;
    };
    QList<Stat> stats;
    for (int p = 0; p < 3; ++p) {
        const bool exists = channels[p] >= 0 && channels[p] < m_store->count();
        QString unit = exists ? m_store->channel(channels[p]).unit : QString();
        QString name = exists ? m_store->channel(channels[p]).name : QStringLiteral("CH%1").arg(channels[p]);
        stats.append({name.toUpper(),
                      live ? QString::number(result.rms[p], 'f', 2) + (unit.isEmpty() ? QString() : QLatin1Char(' ') + unit)
                           : QStringLiteral("—"),
                      live ? result.rms[p] * kSqrt2 / scale : 0.0, phaseColor[p]});
    }
    stats.append({tr("不平衡"), live ? QStringLiteral("%1 %").arg(result.imbalance * 100.0, 0, 'f', 1) : QStringLiteral("—"),
                  std::min(1.0, result.imbalance / 0.2), result.imbalance > 0.1 ? danger : line});
    stats.append({result.frequency > 0 ? tr("频率 · 正序") : result.frequency < 0 ? tr("频率 · 反序") : tr("频率"),
                  result.frequency != 0.0 ? QStringLiteral("%1 Hz").arg(std::abs(result.frequency), 0, 'f', 1)
                                          : QStringLiteral("—"),
                  0.0, line});
    const int columns = width() < 300 ? 3 : int(stats.size());
    const double columnWidth = (width() - 20.0) / columns;
    QFont small = mono;
    small.setPixelSize(std::clamp(int(hud * 0.2), 8, 12));
    QFont big = mono;
    // 数字最长像「50.0 Hz」「7.07 A」，等宽字一个字约 0.6 个字号宽，按一栏放得下 8 个字算
    big.setPixelSize(std::clamp(std::min(int(hud * 0.34), int((columnWidth - 10) / 8 / 0.62)), 10, 26));
    big.setBold(true);
    for (int i = 0; i < columns; ++i) {
        const Stat &stat = stats[i];
        const double x = 10 + i * columnWidth;
        const QRectF cell(x, art + 4, columnWidth - 10, hud - 8);
        painter.setFont(small);
        painter.setPen(withAlpha(dim.lighter(160), 1.0));
        painter.drawText(cell, Qt::AlignLeft | Qt::AlignTop,
                         QFontMetricsF(small).elidedText(stat.label, Qt::ElideRight, cell.width()));
        painter.setFont(big);
        painter.setPen(stat.color);
        painter.drawText(cell.adjusted(0, 0, 0, -5), Qt::AlignLeft | Qt::AlignBottom,
                         QFontMetricsF(big).elidedText(stat.value, Qt::ElideRight, cell.width()));
        painter.fillRect(QRectF(cell.left(), cell.bottom() - 1, cell.width(), 1), withAlpha(dim, 0.7));
        painter.fillRect(QRectF(cell.left(), cell.bottom() - 2, cell.width() * std::clamp(stat.ratio, 0.0, 1.0), 3),
                         withAlpha(stat.color, 0.9));
    }

    // 全屏时左上角写个标题(平时是控件的名字)；没数据时中间一行提示
    if (isWindow()) {
        QFont title = mono;
        title.setPixelSize(std::clamp(int(height() * 0.022), 12, 24));
        title.setBold(true);
        painter.setFont(title);
        painter.setPen(line);
        painter.drawText(QPointF(24, 24 + title.pixelSize()), tr("三相电流 · 光环"));
        painter.setFont(small);
        painter.setPen(dim.lighter(160));
        painter.drawText(QPointF(24, 30 + title.pixelSize() + small.pixelSize() * 1.4),
                         slowMotion ? tr("矢量慢放 %1 圈/秒 · 双击或 Esc 退出").arg(kSlowHz)
                                    : tr("实时 · 双击或 Esc 退出"));
    }
    if (!live) {
        painter.setFont(small);
        painter.setPen(dim.lighter(170));
        painter.drawText(QRectF(centre.x() - inner, centre.y() - 20, inner * 2, 40), Qt::AlignCenter | Qt::TextWordWrap,
                         tr("右键「设置…」选三相的通道"));
    }
}

// ---------- 控件 ----------

HaloTile::HaloTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                   QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_window(window)
    , m_meter(meter)
    , m_view(new HaloView(store, window, meter, this))
{
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("环带三段是 A / B / C 相的小面板，光束长短跟这一相的瞬时值；中间是三相合成的电流矢量，"
                          "平衡时余辉是正圆，不平衡变椭圆，缺相是一条线。双击全屏，右键「设置…」选通道、量程、报警"));
    connect(m_view, &HaloView::fullScreenRequested, this, &HaloTile::showFullScreenView);
    // 刚放上来还没设置：通道出来时按名字猜一次
    connect(store, &ChannelStore::channelsChanged, this, [this] {
        if (!m_configured)
            guessChannels();
    });
    guessChannels();
}

void HaloTile::guessChannels()
{
    // A相 / Ia / Iu 这种名字，找得到就用；找不到用前三个通道
    const QStringList patterns[3] = {{QStringLiteral("A相"), QStringLiteral("Ia"), QStringLiteral("Iu")},
                                     {QStringLiteral("B相"), QStringLiteral("Ib"), QStringLiteral("Iv")},
                                     {QStringLiteral("C相"), QStringLiteral("Ic"), QStringLiteral("Iw")}};
    int found[3] = {-1, -1, -1};
    for (int p = 0; p < 3; ++p) {
        for (int i = 0; i < m_store->count() && found[p] < 0; ++i) {
            for (const QString &pattern : patterns[p]) {
                if (m_store->channel(i).name.compare(pattern, Qt::CaseInsensitive) == 0
                    || m_store->channel(i).name.startsWith(pattern, Qt::CaseInsensitive)) {
                    found[p] = i;
                    break;
                }
            }
        }
    }
    const bool all = found[0] >= 0 && found[1] >= 0 && found[2] >= 0;
    for (int p = 0; p < 3; ++p)
        m_view->channels[p] = all ? found[p] : p;
}

void HaloTile::showFullScreenView()
{
    // 单独开一个顶层窗口全屏显示，设置照抄；控件被关掉时它也跟着关
    auto *full = new HaloView(m_store, m_window, m_meter);
    full->setAttribute(Qt::WA_DeleteOnClose);
    full->setWindowTitle(tr("光环"));
    full->copySettings(m_view);
    connect(this, &QObject::destroyed, full, &QWidget::close);
    if (QScreen *screen = this->screen())  // 开在控件所在的那块屏幕上
        full->setGeometry(screen->geometry());
    full->showFullScreen();
    full->activateWindow();
    full->setFocus();
}

void HaloTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("光环设置"));
    auto channelBox = [&](int current) {
        auto *box = new QComboBox(&dialog);
        const int count = qMax(m_store->count(), current + 1);
        for (int i = 0; i < count; ++i) {
            const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
            box->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
        }
        box->setCurrentIndex(qMax(0, box->findData(current)));
        return box;
    };
    QComboBox *boxes[3] = {channelBox(m_view->channels[0]), channelBox(m_view->channels[1]),
                           channelBox(m_view->channels[2])};
    auto *window = new QSpinBox(&dialog);
    window->setRange(20, 20000);
    window->setSuffix(tr(" 帧"));
    window->setValue(m_view->windowFrames);
    window->setToolTip(tr("算有效值、画余辉用最近多少帧。至少包含几个电周期，比如 50 Hz、1 kHz 采样时 200 帧是 10 个周期"));
    auto *scale = new QDoubleSpinBox(&dialog);
    scale->setRange(0.0, 1e9);
    scale->setDecimals(3);
    scale->setSpecialValueText(tr("自动"));
    scale->setValue(m_view->fullScale);
    scale->setToolTip(tr("满量程(电流峰值)：外圈最粗、矢量碰到外圈时是多少。自动 = 跟着最近的峰值"));
    auto *warn = new QDoubleSpinBox(&dialog);
    warn->setRange(0.0, 1e9);
    warn->setDecimals(3);
    warn->setSpecialValueText(tr("不报警"));
    warn->setValue(m_view->warnRms);
    warn->setToolTip(tr("哪一相的有效值超过它，那一段变红、一闪一闪"));
    auto *slow = new QCheckBox(tr("矢量慢放(频闪)"), &dialog);
    slow->setChecked(m_view->slowMotion);
    slow->setToolTip(tr("50 Hz 的矢量一秒转 50 圈，直接画只看得到乱闪。打开后像频闪灯一样从最近一圈里挑点画，"
                        "看到的是同样形状、放慢了的旋转，光束按相序一个接一个亮。关掉 = 每次画最新一帧"));
    auto *note = new QLabel(tr("环带三段是 A / B / C 相的小面板(波形、有效值、幅值分布……)，光束长短跟这一相的瞬时值；"
                               "中间是三相合成的电流矢量：平衡时余辉是正圆，哪一相大了小了变椭圆，缺相是一条线。"
                               "底下是有效值、不平衡度、频率和相序。双击光环全屏"),
                            &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("A 相"), boxes[0]);
    form->addRow(tr("B 相"), boxes[1]);
    form->addRow(tr("C 相"), boxes[2]);
    form->addRow(tr("统计窗口"), window);
    form->addRow(tr("满量程"), scale);
    form->addRow(tr("报警(有效值)"), warn);
    form->addRow(QString(), slow);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    for (int p = 0; p < 3; ++p)
        m_view->channels[p] = boxes[p]->currentData().toInt();
    m_view->windowFrames = window->value();
    m_view->fullScale = scale->value();
    m_view->warnRms = warn->value();
    m_view->slowMotion = slow->isChecked();
    m_configured = true;
}

// 保存：{"channels": [10, 11, 12], "window": 200, "fullScale": 0, "warnRms": 0, "slowMotion": true}
QJsonObject HaloTile::saveSettings() const
{
    QJsonObject settings{{"window", m_view->windowFrames},
                         {"fullScale", m_view->fullScale},
                         {"warnRms", m_view->warnRms},
                         {"slowMotion", m_view->slowMotion}};
    if (m_configured)
        settings.insert("channels", QJsonArray{m_view->channels[0], m_view->channels[1], m_view->channels[2]});
    return settings;
}

void HaloTile::loadSettings(const QJsonObject &settings)
{
    const QJsonArray channels = settings.value("channels").toArray();
    m_configured = channels.size() == 3;
    if (m_configured) {
        for (int p = 0; p < 3; ++p)
            m_view->channels[p] = qMax(0, channels.at(p).toInt());
    } else {
        guessChannels();
    }
    m_view->windowFrames = qBound(20, settings.value("window").toInt(200), 20000);
    m_view->fullScale = qMax(0.0, settings.value("fullScale").toDouble(0.0));
    m_view->warnRms = qMax(0.0, settings.value("warnRms").toDouble(0.0));
    m_view->slowMotion = settings.value("slowMotion").toBool(true);
}

void HaloTile::channelRemoved(int index)
{
    for (int &channel : m_view->channels)
        channel = afterRemoval(channel, index, 0);
}

void HaloTile::channelInserted(int index)
{
    for (int &channel : m_view->channels)
        channel = afterInsertion(channel, index);
}

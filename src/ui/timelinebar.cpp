#include "ui/timelinebar.h"

#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "analysis/axissmoother.h"
#include "data/timewindow.h"
#include "ui/smoothing.h"
#include "ui/timelineslider.h"

namespace {

// 每秒刷新 20 次：滑块按小数位置抗锯齿画，实时时每次只挪零点几像素，看着是连续的。
// 滚动、拖动、继续的动画期间跟着 TimeWindow::changed / transitionStep 每帧刷新
constexpr int kRefreshIntervalMs = 50;
constexpr double kWheelScreens = 1.0 / 8;   // 滚轮一格挪八分之一屏
constexpr double kPixelsPerScreen = 400.0;  // 触控板滑 400 像素挪一屏

} // namespace

TimelineBar::TimelineBar(ChannelStore *store, TimeWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
    , m_bar(new TimelineSlider(this))
    , m_label(new QLabel(this))
    , m_pause(new QPushButton(this))
{
    m_bar->setObjectName(QStringLiteral("timeline"));
    m_bar->setToolTip(tr("拖动或点击跳到任意位置，会自动暂停"));

    m_label->setProperty("role", "timelineLabel");
    m_label->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));  // 等宽，数字跳动时不晃
    // 宽度按比较长的样子留够(等宽字体，按字数算)，文字变长变短时滑条不跟着抖
    m_label->setMinimumWidth(QFontMetrics(m_label->font())
                                 .horizontalAdvance(tr("已暂停 · %1").arg(QStringLiteral("9999.999 ~ 9999.999 ms"))));
    m_label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    m_pause->setProperty("size", "small");

    // 拖滑块：先暂停(停在此刻的数据上)，画面用很短的平滑(约 0.1 秒到位)跟着鼠标：跟手，又不像直接跳那么生硬。
    // 点滑轨翻页、滚轮平滑得慢一些(跟纵轴平滑一样)
    connect(m_bar, &TimelineSlider::dragged, this, [this](double back) {
        pause();
        // 暂停时滑条是按暂停那一刻画的，跟 TimeWindow 的「往回翻」同一个算法
        if (Smoothing::timeline())
            m_window->scrollBackSmoothly(back, TimeWindow::kDragFollowMs);
        else
            m_window->setScrollPosition(back);  // 设置里关了时间轴平滑：直接跟着鼠标
    });
    connect(m_bar, &TimelineSlider::paged, this, [this](double frames) {
        pause();
        scrollBy(frames);
    });
    // 拖完松手：画面还在往松手的位置追(拖动有平滑)，滑块先停在松手的地方等它，不往回跳一下(见 refreshSlider)
    connect(m_bar, &TimelineSlider::released, this, [this] { m_releasedDrag = m_window->isScrolling(); });
    // 滑条上的滚轮：一格挪一小段，画面平滑跟过去
    m_bar->installEventFilter(this);
    // 暂停 / 继续是同一个按钮：继续就是回到最新(往回翻的也一起取消)
    connect(m_pause, &QPushButton::clicked, this, [this] { m_window->setPaused(!m_window->isPaused()); });

    // 数据一直在来，时间轴要跟着变：定时刷新，时间窗口一变(缩放、暂停、平滑滚动的每一帧)也马上刷新
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &TimelineBar::refresh);
    timer->start(kRefreshIntervalMs);
    connect(m_window, &TimeWindow::changed, this, &TimelineBar::refresh);
    connect(m_window, &TimeWindow::transitionStep, this, &TimelineBar::refresh);  // 滑块跟着滑回最新

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addWidget(m_bar, 1);
    layout->addWidget(m_label);
    layout->addSpacing(4);
    layout->addWidget(m_pause);

    refresh();
}

// 滑块：整条滑轨是数据，滑块是正在显示的那一段。
//   - 实时：滑轨是缓冲区里的全部数据，滑块贴在最右，数据进来慢慢变短
//   - 暂停：滑轨冻结在暂停那一刻(用户要暂停时时间轴不动)，暂停后又进来的数据不算，
//     滑块只跟着往回翻走。跟 TimeWindow 的「往回翻」是同一个算法，拖滑块直接换算
//   - 继续：滑块从冻结时的位置和长度，平滑地(跟纵轴平滑同样快慢)过渡到实时的位置，不跳
void TimelineBar::refreshSlider()
{
    const TimeWindow::Range range = m_window->currentRange();
    const double shown = double(qMax<qsizetype>(1, range.count));
    const bool paused = m_window->isPaused();
    double maxBack = 0.0;
    double back = 0.0;
    if (m_releasedDrag && !m_window->isScrolling())
        m_releasedDrag = false;  // 画面追上了
    if (paused) {
        // 缓冲区里到暂停那一刻为止的数据：窗口左边前面的 + 往回翻的
        maxBack = double(range.first) + double(range.scrolledBack);
        // 缓冲区满了以后，暂停期间最老的数据还在被挤掉，上面这个数会一点点变小，滑块就会慢慢左移。
        // 总长度冻结在暂停那一刻(往新数据那边翻、暂停那一刻往后挪时会变大，跟着变大)
        // 清空了数据(总帧数变少)：原来冻结的长度已经没意义，按清空后的数据重新冻结
        const qint64 total = m_store->totalFrames();
        if (!m_wasPaused || maxBack > m_frozenMaxBack || total < m_frozenTotal)
            m_frozenMaxBack = maxBack;
        m_frozenTotal = total;
        maxBack = m_frozenMaxBack;
        back = m_releasedDrag ? m_window->scrollTarget() : double(range.scrolledBack) + range.fraction;
    } else {
        const double buffered = double(m_store->bufferedFrames());
        maxBack = qMax(0.0, buffered - shown);
        // 触发对齐停在最新一次有效触发上，仍属于实时接收；不能把两次触发之间
        // 累积的延迟当成用户回看历史，否则滑块会周期性左移、再跳回右边。
        back = m_window->triggerState() == TimeWindow::TriggerState::Triggered
                   ? 0.0 : buffered - double(range.first + range.count) + range.fraction;
    }
    // 换成滑块的长度(占滑轨的几成)和位置(0 = 最左，1 = 最右)
    double width = shown / (maxBack + shown);
    double position = maxBack > 0.0 ? qBound(0.0, (maxBack - back) / maxBack, 1.0) : 1.0;

    if (m_wasPaused && !paused) {  // 刚按了继续：从冻结时的样子开始过渡
        m_blendWidth = m_lastWidth;
        m_blendPosition = m_lastPosition;
        m_blendClock.start();
    }
    m_wasPaused = paused;
    if (paused) {
        m_blendClock.invalidate();
    } else if (m_blendClock.isValid()) {
        const double left = std::exp(-double(m_blendClock.elapsed()) / AxisSmoother::kShrinkMs);
        if (left < 0.001) {
            m_blendClock.invalidate();
        } else {
            width += (m_blendWidth - width) * left;
            position += (m_blendPosition - position) * left;
        }
    }
    m_lastWidth = width;
    m_lastPosition = position;

    // 过渡中用的是比例：换回滑条认的「往回翻帧数」(一屏算 1 帧)
    if (!paused && m_blendClock.isValid()) {
        const double total = width < 1.0 ? (1.0 - width) / width : 0.0;
        m_bar->setState(total, 1.0, total * (1.0 - position));
        return;
    }
    m_bar->setState(maxBack, shown, back);
}

void TimelineBar::refresh()
{
    refreshSlider();
    const TimeWindow::Range range = m_window->currentRange();
    if (range.count == 0) {
        m_label->setText(tr("没有数据"));
    } else {
        const qint64 first = range.firstFrameNumber;
        const qint64 last = first + range.count - 1;
        // 设了 Δt 写时间段，没设写帧号
        const QString span = m_window->hasFrameInterval()
                                 ? FrameTime::formatRange(m_window->timeOfFrame(double(first)),
                                                          m_window->timeOfFrame(double(last)))
                                 : tr("第 %L1 ~ %L2 帧").arg(first).arg(last);
        m_label->setText((m_window->isPaused() ? tr("已暂停 · %1") : tr("实时 · %1")).arg(span));
    }
    const bool paused = m_window->isPaused();
    m_pause->setText(paused ? tr("继续") : tr("暂停"));
    m_pause->setToolTip(paused ? tr("显示已暂停，数据仍在接收和录制。单击回到最新数据并恢复实时显示")
                               : tr("只暂停图表显示，数据仍继续接收和录制"));
}

// 点滑轨翻页、滚轮：开着时间轴平滑就平滑地滑过去，关了直接到位
void TimelineBar::scrollBy(double frames)
{
    m_releasedDrag = false;  // 点滑轨、滚轮：滑块跟着画面走
    if (Smoothing::timeline())
        m_window->scrollBySmoothly(frames);
    else
        m_window->scrollByFrames(frames);
}

void TimelineBar::addWidget(QWidget *widget)
{
    auto *box = static_cast<QHBoxLayout *>(layout());
    box->insertWidget(qMax(0, box->indexOf(m_pause) - 1), widget);  // 作为时间控制簇插在分隔留白前
}

void TimelineBar::pause()
{
    if (!m_window->isPaused())
        m_window->setPaused(true);  // 先暂停：停在此刻的数据上，再往回翻
}

bool TimelineBar::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != m_bar || event->type() != QEvent::Wheel)
        return QWidget::eventFilter(watched, event);
    auto *wheel = static_cast<QWheelEvent *>(event);
    const qsizetype shown = m_window->currentRange().count;
    if (m_window->maxScrollBack() <= 0 || shown <= 0)
        return true;
    // 往上滚 / 往左滑是看更早的数据(跟滚动条原来的方向一样)。横竖哪个方向动得多就按哪个算
    double frames = 0.0;
    const QPoint pixels = wheel->pixelDelta();
    if (!pixels.isNull()) {  // 触控板：按滑了多少像素连续挪
        const int d = std::abs(pixels.x()) > std::abs(pixels.y()) ? pixels.x() : pixels.y();
        frames = d * double(shown) / kPixelsPerScreen;
    } else {  // 鼠标滚轮：一格(120)挪一小段
        const QPoint angle = wheel->angleDelta();
        const int d = std::abs(angle.x()) > std::abs(angle.y()) ? angle.x() : angle.y();
        frames = d / 120.0 * double(shown) * kWheelScreens;
    }
    if (frames == 0.0)
        return true;
    if (!m_window->isPaused()) {
        if (frames < 0.0)
            return true;  // 已经在最新，不能再往新的翻
        m_window->setPaused(true);
    }
    scrollBy(frames);
    return true;
}

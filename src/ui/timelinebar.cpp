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
#include "data/timewindow.h"
#include "ui/timelineslider.h"

namespace {

constexpr int kLabelIntervalMs = 50;    // 时间段文字每秒刷新 20 次就够
constexpr int kSliderIntervalMs = 16;   // 滑块跟屏幕刷新差不多(约 60 次 / 秒)：数据进来时滑块连续变短，不一顿一顿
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

    // 拖滑块、点滑轨：先暂停(停在此刻的数据上)，画面平滑地跟过去
    connect(m_bar, &TimelineSlider::dragged, this, [this](double back) {
        pause();
        m_window->scrollBackSmoothly(back - behindLatest());  // 滑条上从最新算，换成从暂停那一刻算
    });
    connect(m_bar, &TimelineSlider::paged, this, [this](double frames) {
        pause();
        m_releasedDrag = false;  // 点滑轨翻页：滑块跟着画面走
        m_window->scrollBySmoothly(frames);
    });
    // 拖完松手：画面还在往松手的位置滑，滑块先停在松手的地方等它(见 refreshSlider)
    connect(m_bar, &TimelineSlider::released, this, [this] { m_releasedDrag = m_window->isScrolling(); });
    // 滑条上的滚轮：一格挪一小段，画面平滑跟过去
    m_bar->installEventFilter(this);
    // 暂停 / 继续是同一个按钮：继续就是回到最新(往回翻的也一起取消)
    connect(m_pause, &QPushButton::clicked, this, [this] { m_window->setPaused(!m_window->isPaused()); });

    // 数据一直在来，时间轴要跟着变：定时刷新，时间窗口一变(缩放、暂停)也马上刷新。
    // 滑块按屏幕刷新的节奏刷(没变化时 setState 不重画，不费事)，文字慢一点
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &TimelineBar::refresh);
    timer->start(kLabelIntervalMs);
    auto *sliderTimer = new QTimer(this);
    sliderTimer->setTimerType(Qt::PreciseTimer);
    connect(sliderTimer, &QTimer::timeout, this, &TimelineBar::refreshSlider);
    sliderTimer->start(kSliderIntervalMs);
    connect(m_window, &TimeWindow::changed, this, &TimelineBar::refresh);
    connect(m_window, &TimeWindow::transitionStep, this, &TimelineBar::refresh);  // 滑块跟着滑回最新

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    layout->addWidget(m_bar, 1);
    layout->addWidget(m_label);
    layout->addWidget(m_pause);

    refresh();
}

// 滑块按缓冲区里的实际位置画：整条滑轨是缓冲区里的全部数据，滑块是正在显示的那一段。
// 暂停后数据还在进来，滑块会慢慢往左挪(看的那一段离最新越来越远)；继续时从那里滑回最右，不跳。
// 「往回翻」在 TimeWindow 里是从暂停那一刻算的，滑条上是从最新算的，两边差 behindLatest() 帧
void TimelineBar::refreshSlider()
{
    const TimeWindow::Range range = m_window->currentRange();
    const double buffered = double(m_store->bufferedFrames());
    const double shown = double(qMax<qsizetype>(1, range.count));
    // 拖完松手后画面还没追上：滑块停在松手的位置，不跟着画面往回跳一下再滑过去
    if (m_releasedDrag && !m_window->isScrolling())
        m_releasedDrag = false;
    const double back = m_releasedDrag ? m_window->scrollTarget() + behindLatest()
                                       : buffered - double(range.first + range.count) + range.fraction;
    m_bar->setState(qMax(0.0, buffered - shown), shown, back);
}

// 暂停那一刻离最新差多少帧(暂停后又进来的)：滑条上的位置减掉它，就是 TimeWindow 的「往回翻」
double TimelineBar::behindLatest() const
{
    const TimeWindow::Range range = m_window->currentRange();
    return double(m_store->bufferedFrames() - (range.first + range.count)) - double(range.scrolledBack);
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
                                 ? FrameTime::formatRange(m_window->secondsOfFrame(double(first)),
                                                          m_window->secondsOfFrame(double(last)))
                                 : tr("第 %L1 ~ %L2 帧").arg(first).arg(last);
        m_label->setText((m_window->isPaused() ? tr("已暂停 · %1") : tr("实时 · %1")).arg(span));
    }
    const bool paused = m_window->isPaused();
    m_pause->setText(paused ? tr("继续") : tr("暂停"));
    m_pause->setToolTip(paused ? tr("显示已暂停，数据仍在接收和录制。点一下回到最新、恢复实时")
                               : tr("只暂停图表显示，数据仍继续接收和录制"));
}

void TimelineBar::addWidget(QWidget *widget)
{
    auto *box = static_cast<QHBoxLayout *>(layout());
    box->insertWidget(box->indexOf(m_pause), widget);  // 插在「暂停」按钮前面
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
    m_releasedDrag = false;  // 滚轮：滑块跟着画面走
    m_window->scrollBySmoothly(frames);
    return true;
}

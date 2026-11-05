#include "ui/timelinebar.h"

#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "data/timewindow.h"

namespace {

constexpr int kRefreshIntervalMs = 50;  // 每秒刷新 20 次，滑块跟得上数据，又不占 CPU
constexpr double kWheelScreens = 1.0 / 8;   // 滚轮一格挪八分之一屏
constexpr double kPixelsPerScreen = 400.0;  // 触控板滑 400 像素挪一屏

} // namespace

TimelineBar::TimelineBar(ChannelStore *store, TimeWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
    , m_bar(new QScrollBar(Qt::Horizontal, this))
    , m_label(new QLabel(this))
    , m_pause(new QPushButton(this))
{
    // 借用 Qt 自带的滚动条当时间轴：它天生就有"滑轨 + 长度可变的滑块"，拖动、点滑轨翻页都现成
    m_bar->setObjectName(QStringLiteral("timeline"));
    m_bar->setToolTip(tr("拖动或点击跳到任意位置，会自动暂停"));

    m_label->setProperty("role", "timelineLabel");
    m_label->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));  // 等宽，数字跳动时不晃
    // 宽度按比较长的样子留够(等宽字体，按字数算)，文字变长变短时滑条不跟着抖
    m_label->setMinimumWidth(QFontMetrics(m_label->font())
                                 .horizontalAdvance(tr("已暂停 · %1").arg(QStringLiteral("9999.999 ~ 9999.999 ms"))));
    m_label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    m_pause->setProperty("size", "small");

    // valueChanged 只会在用户拖动或点击时发出：refresh() 里程序自己改滑块时用 QSignalBlocker 屏蔽了
    connect(m_bar, &QScrollBar::valueChanged, this, &TimelineBar::jumpTo);
    // 滚轮自己处理：滚动条自带的是一格跳一大截、没有过渡；这里一格挪一小段，画面平滑跟过去
    m_bar->installEventFilter(this);
    // 拖完松手：画面还在往松手的位置滑，滑块先停在松手的地方等它(见 refresh)
    connect(m_bar, &QScrollBar::sliderReleased, this, [this] { m_releasedDrag = m_window->isScrolling(); });
    // 暂停 / 继续是同一个按钮：继续就是回到最新(往回翻的也一起取消)
    connect(m_pause, &QPushButton::clicked, this, [this] { m_window->setPaused(!m_window->isPaused()); });

    // 数据一直在来，时间轴要跟着变：定时刷新，时间窗口一变(缩放、暂停)也马上刷新
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &TimelineBar::refresh);
    timer->start(kRefreshIntervalMs);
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

// 滑块位置 = 从最老的数据往右数第几帧。最右边是最新，往左是往回翻，
// 所以 位置 = 最多能往回翻的帧数 - 实际往回翻的帧数
void TimelineBar::refresh()
{
    const qint64 maxBack = m_window->maxScrollBack();
    const TimeWindow::Range range = m_window->currentRange();

    // 用户正按着滑块拖的时候不要去改它，不然滑块会在手底下跳
    if (!m_bar->isSliderDown()) {
        const QSignalBlocker blocker(m_bar);
        m_bar->setRange(0, int(maxBack));
        m_bar->setPageStep(int(qMax<qsizetype>(1, range.count)));  // 滑块长度 ∝ 显示的帧数
        m_bar->setSingleStep(int(qMax<qsizetype>(1, range.count / 10)));
        // 拖完松手后画面还没追上：滑块停在松手的位置，不跟着画面往回跳一下再滑过去。
        // 滚轮、点滑轨时滑块跟着画面一起平滑地走
        if (m_releasedDrag && !m_window->isScrolling())
            m_releasedDrag = false;
        const double back = m_releasedDrag ? m_window->scrollTarget() : double(range.scrolledBack);
        m_bar->setValue(int(maxBack - qint64(std::llround(back))));
    }
    m_bar->setEnabled(maxBack > 0);  // 数据还不够一屏，没什么好拖的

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

// 拖滑块、点滑轨：画面平滑地跟到那个位置(不是一下跳过去、也不一帧一帧地跳)
void TimelineBar::jumpTo(int position)
{
    if (!m_bar->isSliderDown())
        m_releasedDrag = false;  // 点滑轨翻页：滑块跟着画面走
    if (!m_window->isPaused())
        m_window->setPaused(true);  // 先暂停：停在此刻的数据上，再往回跳
    m_window->scrollBackSmoothly(double(m_window->maxScrollBack() - position));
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

#include "ui/terminalview.h"

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHideEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "data/terminalscreen.h"
#include "ui/theme.h"

namespace {

// 同一个终端屏幕，现在由哪个窗口决定行列数(最后获得焦点的那个)。存在屏幕对象的属性里，几个窗口都能看到
const char *const kDriverProperty = "velixTerminalDriver";
constexpr int kSizeHintMs = 1500;
constexpr int kNoticeMs = 3000;  // 底部提示显示多久
constexpr int kBlinkMs = 530;

// 右侧固定预留滚动条空间，避免历史行出现/消失引起终端列数抖动和重排
constexpr int kMarginLeft = 6;
constexpr int kMarginTop = 4;
constexpr int kMarginRight = 12;
constexpr int kMarginBottom = 4;

bool isCopy(const QKeyEvent *event)
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_C && event->modifiers() == Qt::ControlModifier;  // ⌘C(Qt 在 mac 上把 ⌘ 叫 Control)
#else
    return (event->key() == Qt::Key_C && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier))
        || (event->key() == Qt::Key_Insert && event->modifiers() == Qt::ControlModifier);
#endif
}

bool isPaste(const QKeyEvent *event)
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_V && event->modifiers() == Qt::ControlModifier;
#else
    return (event->key() == Qt::Key_V && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier))
        || (event->key() == Qt::Key_Insert && event->modifiers() == Qt::ShiftModifier);
#endif
}

int qtButtonToVTerm(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return 1;
    case Qt::MiddleButton: return 2;
    case Qt::RightButton: return 3;
    default: return 0;
    }
}

bool isWordCell(const TerminalScreen::Cell &cell)
{
    if (cell.text.isEmpty() || cell.text == QLatin1String(" "))
        return false;
    const QChar ch = cell.text.at(0);
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

} // namespace

TerminalView::TerminalView(TerminalScreen *screen, QWidget *parent)
    : QWidget(parent)
    , m_screen(screen)
    , m_font(QFontDatabase::systemFont(QFontDatabase::FixedFont))
    , m_scrollBar(new QScrollBar(Qt::Vertical, this))
    , m_blinkTimer(new QTimer(this))
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled);  // 中文输入法打的字也能收到
    setCursor(Qt::IBeamCursor);
    setMinimumSize(120, 60);

    const QFontMetrics metrics(m_font);
    m_cellSize = QSize(qMax(1, metrics.horizontalAdvance(QLatin1Char('M'))), qMax(1, metrics.height()));
    m_ascent = metrics.ascent();

    m_scrollBar->setCursor(Qt::ArrowCursor);
    m_scrollBar->hide();
    connect(m_scrollBar, &QScrollBar::valueChanged, this, [this](int value) {
        if (m_syncingScrollBar)
            return;
        m_scroll = qBound(0, m_scrollBar->maximum() - value, m_screen ? m_screen->historySize() : 0);
        updateBlinkTimer();
        update();
    });

    m_blinkTimer->setInterval(kBlinkMs);
    connect(m_blinkTimer, &QTimer::timeout, this, [this] {
        m_cursorPhaseOn = !m_cursorPhaseOn;
        update();
    });

    m_lastHistorySize = screen ? screen->historySize() : 0;
    connect(Theme::notifier(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
    // 屏幕内容变了就重画；有新输出时，往上翻着的话保持看的位置不动
    connect(screen, &TerminalScreen::changed, this, &TerminalView::onScreenChanged);
    // 行列数变了：显示 1.5 秒「列 × 行」，到时间再重画一次把它去掉
    connect(screen, &TerminalScreen::sizeChanged, this, [this] {
        m_sizeShown.start();
        update();
        QTimer::singleShot(kSizeHintMs + 50, this, qOverload<>(&QWidget::update));
    });
}

TerminalView::~TerminalView()
{
    // 这个窗口可能是"决定行列数"的那个。如果它被删了(比如关掉控制台控件)，
    // 屏幕属性里还留着它的地址，下一个终端视图 show 时 qobject_cast 就会解引用悬空指针。
    if (!m_screen)
        return;
    if (m_screen->property(kDriverProperty).value<QObject *>() == this)
        m_screen->setProperty(kDriverProperty, QVariant());
}

QSize TerminalView::cellSize() const
{
    return m_cellSize;
}

void TerminalView::applySize()
{
    if (!m_screen)
        return;
    const QSize cell = cellSize();
    const int availW = width() - kMarginLeft - kMarginRight;
    const int availH = height() - kMarginTop - kMarginBottom;
    m_screen->resize(availH / cell.height(), availW / cell.width());
}

// 终端屏幕的行列数只能听一个窗口的(工作台可能同时有多个终端显示同一块屏幕，大小不一样)。
// 规则：最后点过的那个说了算；它看不见了(被藏起来、切到别的标签)，就换成看得见的这个。
// 行列数要跟服务器(SSH)以为的一样，不然 vi、Claude Code 这类重画界面的程序会画乱
void TerminalView::takeSizeIfNeeded(bool force)
{
    if (!m_screen || !isVisible())
        return;  // 屏幕没了 / 自己看不见：大小不作数
    auto *driver = qobject_cast<QWidget *>(m_screen->property(kDriverProperty).value<QObject *>());
    if (force || !driver || driver == this || !driver->isVisible()) {
        m_screen->setProperty(kDriverProperty, QVariant::fromValue<QObject *>(this));
        applySize();
    }
}

void TerminalView::onScreenChanged()
{
    if (!m_screen)
        return;
    setMouseTracking(m_screen->mouseTrackingMove());
    const int hist = m_screen->historySize();
    if (m_screen->inAltScreen() || hist == 0) {
        m_scroll = 0;
    } else if (m_scroll > 0 && hist > m_lastHistorySize) {
        m_scroll = qMin(m_scroll + (hist - m_lastHistorySize), hist);
    }
    m_scroll = qBound(0, m_scroll, hist);
    m_lastHistorySize = hist;
    syncScrollBar();
    if (m_scroll == 0)
        resetCursorBlink();
    else
        updateBlinkTimer();
    update();
}

void TerminalView::syncScrollBar()
{
    if (!m_screen) {
        m_scrollBar->hide();
        return;
    }
    const int hist = m_screen->historySize();
    const bool show = !m_screen->inAltScreen() && hist > 0;
    m_syncingScrollBar = true;
    m_scrollBar->setVisible(show);
    if (show) {
        m_scrollBar->setRange(0, hist);
        m_scrollBar->setPageStep(qMax(1, m_screen->rows()));
        m_scrollBar->setValue(qBound(0, hist - m_scroll, hist));
    }
    m_syncingScrollBar = false;
}

void TerminalView::updateBlinkTimer()
{
    const bool shouldBlink = hasFocus() && isVisible() && m_screen && m_screen->cursorVisible()
        && m_screen->cursorBlink() && m_scroll == 0;
    if (shouldBlink) {
        if (!m_blinkTimer->isActive())
            m_blinkTimer->start();
    } else {
        m_blinkTimer->stop();
        m_cursorPhaseOn = true;
    }
}

void TerminalView::resetCursorBlink()
{
    m_cursorPhaseOn = true;
    if (hasFocus() && isVisible() && m_screen && m_screen->cursorVisible()
        && m_screen->cursorBlink() && m_scroll == 0) {
        m_blinkTimer->start();
    } else {
        m_blinkTimer->stop();
    }
}

void TerminalView::scrollBy(int deltaLines)
{
    if (!m_screen || m_screen->inAltScreen())
        return;
    m_scroll = qBound(0, m_scroll + deltaLines, m_screen->historySize());
    syncScrollBar();
    updateBlinkTimer();
    update();
}

void TerminalView::scrollToBottom()
{
    m_scroll = 0;
    syncScrollBar();
    resetCursorBlink();
    update();
}

void TerminalView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    const int sbWidth = qBound(6, m_scrollBar->sizeHint().width(), kMarginRight);
    m_scrollBar->setGeometry(width() - sbWidth - 2, 2, sbWidth, qMax(0, height() - 4));
    takeSizeIfNeeded(false);
    syncScrollBar();
}

void TerminalView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    takeSizeIfNeeded(false);
    syncScrollBar();
    updateBlinkTimer();
}

void TerminalView::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    m_blinkTimer->stop();
}

void TerminalView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    takeSizeIfNeeded(true);
    if (m_screen)
        m_screen->sendFocus(true);
    resetCursorBlink();
    emit focusChanged(true);
    update();
}

void TerminalView::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    m_preedit.clear();
    if (m_screen)
        m_screen->sendFocus(false);
    m_blinkTimer->stop();
    m_cursorPhaseOn = true;
    emit focusChanged(false);
    update();  // 光标从实心变空心
}

int TerminalView::topRow() const
{
    return m_screen ? -qMin(m_scroll, m_screen->historySize()) : 0;
}

void TerminalView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QColor defaultFg = Theme::color(QStringLiteral("text"));
    const QColor defaultBg = Theme::color(QStringLiteral("inputBg"));
    const QColor selection = Theme::color(QStringLiteral("accent"));
    painter.fillRect(rect(), defaultBg);
    if (!m_screen)
        return;

    const QSize cell = cellSize();
    painter.setFont(m_font);
    bool curBold = false;
    bool curItalic = false;
    bool curUnderline = false;

    const int visibleRows = qMin(m_screen->rows(), (height() - kMarginTop - kMarginBottom) / cell.height() + 1);
    const int top = topRow();
    for (int i = 0; i < visibleRows; ++i) {
        const int row = top + i;
        const int y = kMarginTop + i * cell.height();
        for (int col = 0; col < m_screen->cols(); ++col) {
            const TerminalScreen::Cell c = m_screen->cell(row, col);
            if (c.width == 0)
                continue;  // 宽字的后半格，前半格已经画了
            const int x = kMarginLeft + col * cell.width();
            if (x > width())
                break;
            QColor fg = c.fg.isValid() ? c.fg : defaultFg;
            QColor bg = c.bg.isValid() ? c.bg : QColor();
            if (c.reverse) {  // 反显：前景背景对调
                const QColor oldFg = fg;
                fg = bg.isValid() ? bg : defaultBg;
                bg = oldFg;
            }
            const QRect box(x, y, cell.width() * qMax(1, c.width), cell.height());
            if (isSelected(row, col)) {
                QColor sel = selection;
                sel.setAlphaF(0.45);
                painter.fillRect(box, sel);
            } else if (bg.isValid()) {
                painter.fillRect(box, bg);
            }
            if (!c.text.isEmpty() && c.text != QLatin1String(" ")) {
                if (c.bold != curBold || c.italic != curItalic || c.underline != curUnderline) {
                    QFont font = m_font;
                    font.setBold(c.bold);
                    font.setItalic(c.italic);
                    font.setUnderline(c.underline);
                    painter.setFont(font);
                    curBold = c.bold;
                    curItalic = c.italic;
                    curUnderline = c.underline;
                }
                painter.setPen(fg);
                painter.drawText(x, y + m_ascent, c.text);
            }
        }
    }

    // 光标：在最底下看的时候才画(往上翻历史时光标不在画面里)
    if (m_scroll == 0 && m_screen->cursorVisible()) {
        const QPoint pos = m_screen->cursor();
        const TerminalScreen::Cell under = m_screen->cell(pos.y(), pos.x());
        const int cw = qMax(1, under.width) * cell.width();
        const QRect box(kMarginLeft + pos.x() * cell.width(), kMarginTop + pos.y() * cell.height(), cw, cell.height());
        if (!hasFocus()) {
            painter.setPen(selection);
            painter.drawRect(box.adjusted(0, 0, -1, -1));
        } else if (m_cursorPhaseOn) {
            switch (m_screen->cursorShape()) {
            case TerminalScreen::CursorShape::Block: {
                painter.fillRect(box, selection);
                if (!under.text.isEmpty() && under.text != QLatin1String(" ")) {
                    if (under.bold != curBold || under.italic != curItalic || under.underline != curUnderline) {
                        QFont font = m_font;
                        font.setBold(under.bold);
                        font.setItalic(under.italic);
                        font.setUnderline(under.underline);
                        painter.setFont(font);
                        curBold = under.bold;
                        curItalic = under.italic;
                        curUnderline = under.underline;
                    }
                    painter.setPen(Theme::color(QStringLiteral("onAccent")));
                    painter.drawText(box.x(), box.y() + m_ascent, under.text);
                }
                break;
            }
            case TerminalScreen::CursorShape::Underline:
                painter.fillRect(QRect(box.x(), box.bottom() - 1, box.width(), 2), selection);
                break;
            case TerminalScreen::CursorShape::Bar:
                painter.fillRect(QRect(box.x(), box.y(), 2, box.height()), selection);
                break;
            }
        }
    }

    // 输入法正在组合的候选文字：原地浮在光标处并带下划线
    if (!m_preedit.isEmpty() && m_scroll == 0) {
        const QPoint pos = m_screen->cursor();
        const int px = kMarginLeft + pos.x() * cell.width();
        const int py = kMarginTop + pos.y() * cell.height();
        const QFontMetrics metrics(m_font);
        const int pw = qMax(cell.width(), metrics.horizontalAdvance(m_preedit));
        const QRect preBox(px, py, pw, cell.height());
        painter.fillRect(preBox, Theme::color(QStringLiteral("surfaceBg")));
        painter.fillRect(QRect(px, preBox.bottom(), pw, 2), selection);
        painter.setFont(m_font);
        painter.setPen(defaultFg);
        painter.drawText(px, py + m_ascent, m_preedit);
    }

    // 底部提示：一行，太长的话尾巴变成 …
    if (m_noticeShown.isValid() && m_noticeShown.elapsed() < kNoticeMs && !m_notice.isEmpty()) {
        const QFont font = QWidget::font();  // 提示用界面字体，跟终端的等宽字区分开
        const QFontMetrics metrics(font);
        const QString text = metrics.elidedText(m_notice, Qt::ElideRight, qMax(60, width() - 60));
        QRect area = metrics.boundingRect(text).adjusted(-12, -6, 12, 6);
        area.moveCenter(QPoint(width() / 2, height() - area.height() / 2 - 12));
        QColor back = Theme::color(QStringLiteral("surfaceBg"));
        back.setAlphaF(0.92);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(Theme::color(QStringLiteral("border")), 1));
        painter.setBrush(back);
        painter.drawRoundedRect(area, 8, 8);
        painter.setFont(font);
        painter.setPen(defaultFg);
        painter.drawText(area, Qt::AlignCenter, text);
    }

    // 刚改过大小：中间显示「列 × 行」
    if (m_sizeShown.isValid() && m_sizeShown.elapsed() < kSizeHintMs) {
        const QString text = QStringLiteral("%1 × %2").arg(m_screen->cols()).arg(m_screen->rows());
        QFont font = m_font;
        font.setPointSizeF(m_font.pointSizeF() * 1.6);
        const QRect box = QFontMetrics(font).boundingRect(text).adjusted(-14, -8, 14, 8);
        QRect area = box;
        area.moveCenter(rect().center());
        QColor back = Theme::color(QStringLiteral("surfaceBg"));
        back.setAlphaF(0.9);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(back);
        painter.drawRoundedRect(area, 8, 8);
        painter.setFont(font);
        painter.setPen(defaultFg);
        painter.drawText(area, Qt::AlignCenter, text);
    }
}

void TerminalView::showNotice(const QString &text)
{
    m_notice = text;
    m_noticeShown.start();
    update();
    QTimer::singleShot(kNoticeMs + 50, this, qOverload<>(&QWidget::update));  // 到时间重画一次把它去掉
}

bool TerminalView::event(QEvent *event)
{
    // 程序里有些快捷键(比如 ⌘W、Ctrl+Tab)会在按键到达控件之前被拿走。
    // ShortcutOverride：告诉 Qt"这个键我自己要"，除了复制粘贴，按键都留给终端
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (!isCopy(key) && !isPaste(key)) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

bool TerminalView::focusNextPrevChild(bool)
{
    return false;  // Tab 键不切换焦点，发给设备(很多 shell 用 Tab 补全)
}

void TerminalView::keyPressEvent(QKeyEvent *event)
{
    if (!m_screen) {
        QWidget::keyPressEvent(event);
        return;
    }
    if (isCopy(event)) {
        copySelection();
        return;
    }
    if (isPaste(event)) {
        pasteClipboard();
        return;
    }
    // 终端翻历史快捷键（非备用屏幕下 Shift+PageUp / PageDown / Home / End）
    if (!m_screen->inAltScreen() && (event->modifiers() & Qt::ShiftModifier)) {
        if (event->key() == Qt::Key_PageUp) {
            scrollBy(qMax(1, m_screen->rows() - 1));
            return;
        }
        if (event->key() == Qt::Key_PageDown) {
            scrollBy(-qMax(1, m_screen->rows() - 1));
            return;
        }
        if (event->key() == Qt::Key_Home) {
            m_scroll = m_screen->historySize();
            syncScrollBar();
            updateBlinkTimer();
            update();
            return;
        }
        if (event->key() == Qt::Key_End) {
            scrollToBottom();
            return;
        }
    }
    if (m_screen->sendKey(event->key(), event->modifiers(), event->text())) {
        // 打字：回到最底下，清掉选中并重置光标闪烁相位
        m_scroll = 0;
        m_hasSelection = false;
        m_selStart = m_selEnd = {};
        syncScrollBar();
        resetCursorBlink();
        update();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TerminalView::inputMethodEvent(QInputMethodEvent *event)
{
    m_preedit = event->preeditString();
    // 输入法确定了的字(比如选好的中文)发给设备；正在拼的拼音不发，原地预览
    if (!event->commitString().isEmpty() && m_screen) {
        m_scroll = 0;
        m_hasSelection = false;
        m_selStart = m_selEnd = {};
        m_screen->sendText(event->commitString());
        syncScrollBar();
        resetCursorBlink();
    }
    update();
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (query == Qt::ImEnabled)
        return true;
    // 输入法候选框跟着光标走
    if (query == Qt::ImCursorRectangle && m_screen) {
        const QSize cell = cellSize();
        const QPoint pos = m_screen->cursor();
        return QRect(kMarginLeft + pos.x() * cell.width(), kMarginTop + pos.y() * cell.height(),
                     cell.width(), cell.height());
    }
    return QWidget::inputMethodQuery(query);
}

void TerminalView::wheelEvent(QWheelEvent *event)
{
    if (!m_screen) {
        event->ignore();
        return;
    }
    const int delta = event->angleDelta().y();
    const bool remoteMouse = m_screen->mouseReporting() && !(event->modifiers() & Qt::ShiftModifier);
    if (remoteMouse) {
        if (delta != 0) {
            const QPoint pt = screenCellAt(event->position().toPoint());
            m_screen->sendMouseMove(pt.y(), pt.x(), event->modifiers());
            m_screen->sendMouseButton(delta > 0 ? 4 : 5, true, event->modifiers());
        }
        event->accept();
        return;
    }
    if (m_screen->inAltScreen()) {
        if (delta != 0) {
            const int key = delta > 0 ? Qt::Key_Up : Qt::Key_Down;
            const int steps = qBound(1, std::abs(delta) / 40, 5);
            for (int i = 0; i < steps; ++i)
                m_screen->sendKey(key, Qt::NoModifier, QString());
        }
        event->accept();
        return;
    }
    // 一格滚轮 = 3 行。往上(正数)翻历史
    int lines = delta / 40;
    if (lines == 0 && delta != 0)
        lines = delta > 0 ? 1 : -1;
    scrollBy(lines);
    event->accept();
}

QPoint TerminalView::screenCellAt(const QPoint &pos) const
{
    if (!m_screen)
        return {};
    const QSize cell = cellSize();
    const int col = qBound(0, (pos.x() - kMarginLeft) / cell.width(), m_screen->cols() - 1);
    const int row = qBound(0, (pos.y() - kMarginTop) / cell.height(), m_screen->rows() - 1);
    return QPoint(col, row);
}

QPoint TerminalView::cellAt(const QPoint &pos) const
{
    const QPoint screenPos = screenCellAt(pos);
    return QPoint(screenPos.x(), topRow() + screenPos.y());
}

void TerminalView::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    if (!m_screen)
        return;
    const bool remoteMouse = m_screen->mouseReporting() && !(event->modifiers() & Qt::ShiftModifier);
    if (remoteMouse) {
        const QPoint pt = screenCellAt(event->position().toPoint());
        m_screen->sendMouseMove(pt.y(), pt.x(), event->modifiers());
        if (const int btn = qtButtonToVTerm(event->button()))
            m_screen->sendMouseButton(btn, true, event->modifiers());
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const QPoint pos = cellAt(event->position().toPoint());
        if (m_doubleClickTimer.isValid() && m_doubleClickTimer.elapsed() <= QApplication::doubleClickInterval()
            && pos.y() == m_lastDoubleClickRow) {
            m_selStart = QPoint(0, pos.y());
            m_selEnd = QPoint(m_screen->cols() - 1, pos.y());
            m_hasSelection = true;
            m_selecting = false;
            m_doubleClickTimer.invalidate();
            update();
            return;
        }
        m_selStart = m_selEnd = pos;
        m_hasSelection = false;
        m_selecting = true;
        update();
    }
}

void TerminalView::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_screen)
        return;
    const bool remoteMouse = m_screen->mouseReporting() && !(event->modifiers() & Qt::ShiftModifier);
    if (remoteMouse) {
        const QPoint pt = screenCellAt(event->position().toPoint());
        m_screen->sendMouseMove(pt.y(), pt.x(), event->modifiers());
        event->accept();
        return;
    }
    if (m_selecting && (event->buttons() & Qt::LeftButton)) {
        m_selEnd = cellAt(event->position().toPoint());
        if (m_selEnd != m_selStart)
            m_hasSelection = true;
        update();
    }
}

void TerminalView::mouseReleaseEvent(QMouseEvent *event)
{
    m_selecting = false;
    if (!m_screen)
        return;
    if (m_screen->mouseReporting() && !(event->modifiers() & Qt::ShiftModifier)) {
        const QPoint pt = screenCellAt(event->position().toPoint());
        m_screen->sendMouseMove(pt.y(), pt.x(), event->modifiers());
        if (const int btn = qtButtonToVTerm(event->button()))
            m_screen->sendMouseButton(btn, false, event->modifiers());
        event->accept();
    }
}

void TerminalView::mouseDoubleClickEvent(QMouseEvent *event)
{
    setFocus();
    if (!m_screen)
        return;
    if (m_screen->mouseReporting() && !(event->modifiers() & Qt::ShiftModifier)) {
        mousePressEvent(event);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;

    QPoint pos = cellAt(event->position().toPoint());
    int col = pos.x();
    const int row = pos.y();
    if (col > 0 && m_screen->cell(row, col).width == 0)
        --col;

    const TerminalScreen::Cell hit = m_screen->cell(row, col);
    int left = col;
    int right = col;
    if (isWordCell(hit)) {
        while (left > 0) {
            const int prev = (left >= 2 && m_screen->cell(row, left - 1).width == 0) ? left - 2 : left - 1;
            if (!isWordCell(m_screen->cell(row, prev)))
                break;
            left = prev;
        }
        while (right + 1 < m_screen->cols()) {
            const int next = (m_screen->cell(row, right).width == 2 && right + 1 < m_screen->cols()) ? right + 2 : right + 1;
            if (next >= m_screen->cols())
                break;
            if (m_screen->cell(row, next).width == 0 || !isWordCell(m_screen->cell(row, next)))
                break;
            right = next;
        }
    } else if (hit.text.isEmpty() || hit.text == QLatin1String(" ")) {
        while (left > 0) {
            const TerminalScreen::Cell c = m_screen->cell(row, left - 1);
            if (!c.text.isEmpty() && c.text != QLatin1String(" "))
                break;
            --left;
        }
        while (right + 1 < m_screen->cols()) {
            const TerminalScreen::Cell c = m_screen->cell(row, right + 1);
            if (!c.text.isEmpty() && c.text != QLatin1String(" "))
                break;
            ++right;
        }
    }
    if (m_screen->cell(row, right).width == 2 && right + 1 < m_screen->cols())
        ++right;

    m_selStart = QPoint(left, row);
    m_selEnd = QPoint(right, row);
    m_hasSelection = true;
    m_selecting = false;
    m_lastDoubleClickRow = row;
    m_doubleClickTimer.start();
    update();
}

bool TerminalView::hasSelection() const
{
    return m_hasSelection;
}

void TerminalView::selectAll()
{
    if (!m_screen)
        return;
    const int firstRow = -m_screen->historySize();
    int lastNonEmpty = firstRow - 1;
    for (int r = m_screen->rows() - 1; r >= firstRow; --r) {
        if (!m_screen->lineText(r).isEmpty()) {
            lastNonEmpty = r;
            break;
        }
    }
    if (lastNonEmpty < firstRow) {
        clearSelection();
        return;
    }
    m_selStart = QPoint(0, firstRow);
    m_selEnd = QPoint(m_screen->cols() - 1, lastNonEmpty);
    m_hasSelection = true;
    m_selecting = false;
    update();
}

void TerminalView::clearSelection()
{
    m_hasSelection = false;
    m_selecting = false;
    m_selStart = m_selEnd = {};
    update();
}

bool TerminalView::isSelected(int row, int col) const
{
    if (!m_hasSelection)
        return false;
    // 按阅读顺序排好起点、终点：先比行，再比列
    QPoint a = m_selStart, b = m_selEnd;
    if (a.y() > b.y() || (a.y() == b.y() && a.x() > b.x()))
        std::swap(a, b);
    if (row < a.y() || row > b.y())
        return false;
    if (row == a.y() && col < a.x())
        return false;
    if (row == b.y() && col > b.x())
        return false;
    return true;
}

QString TerminalView::selectedText() const
{
    if (!m_hasSelection || !m_screen)
        return QString();
    QPoint a = m_selStart, b = m_selEnd;
    if (a.y() > b.y() || (a.y() == b.y() && a.x() > b.x()))
        std::swap(a, b);
    QStringList lines;
    for (int row = a.y(); row <= b.y(); ++row) {
        QString line;
        const int from = row == a.y() ? a.x() : 0;
        const int to = row == b.y() ? b.x() : m_screen->cols() - 1;
        for (int col = from; col <= to; ++col) {
            const TerminalScreen::Cell c = m_screen->cell(row, col);
            if (c.width != 0)
                line += c.text.isEmpty() ? QStringLiteral(" ") : c.text;
        }
        // 行尾空白去掉
        qsizetype end = line.size();
        while (end > 0 && line.at(end - 1).isSpace())
            --end;
        lines.append(line.left(end));
    }
    return lines.join(QLatin1Char('\n'));
}

void TerminalView::copySelection()
{
    const QString text = selectedText();
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}

void TerminalView::pasteClipboard()
{
    if (!m_screen)
        return;
    const QString text = QGuiApplication::clipboard()->text();
    if (text.isEmpty())
        return;
    m_scroll = 0;
    m_hasSelection = false;
    m_selStart = m_selEnd = {};
    m_screen->sendText(text);
    syncScrollBar();
    resetCursorBlink();
    update();
}

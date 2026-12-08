#include "data/terminalscreen.h"

#include <vterm.h>

namespace {

// 宽字(中文)后半格在 libvterm 里的标记
constexpr uint32_t kWideContinuation = uint32_t(-1);

bool hasCtrl(Qt::KeyboardModifiers modifiers)
{
    // 修饰键。macOS 上 Qt 把 ⌘ 叫 Control、把真正的 Control 键叫 Meta，终端要的是真正的 Control
#ifdef Q_OS_MACOS
    return modifiers & Qt::MetaModifier;
#else
    return modifiers & Qt::ControlModifier;
#endif
}

VTermModifier toVTermModifiers(Qt::KeyboardModifiers modifiers)
{
    int mod = VTERM_MOD_NONE;
    if (modifiers & Qt::ShiftModifier)
        mod |= VTERM_MOD_SHIFT;
    if (modifiers & Qt::AltModifier)
        mod |= VTERM_MOD_ALT;
    if (hasCtrl(modifiers))
        mod |= VTERM_MOD_CTRL;
    return VTermModifier(mod);
}

} // namespace

// libvterm 的对象和回调都放在这里。回调是 C 函数指针，拿不到 this，
// 所以注册时把 TerminalScreen 的指针当 user 传进去，回调里再转回来(C 库常见的写法，跟单片机 HAL 的回调传 handle 一样)
struct TerminalScreen::Private
{
    TerminalScreen *q;
    VTerm *vt = nullptr;
    VTermScreen *screen = nullptr;
    VTermScreenCallbacks callbacks{};  // {}：所有函数指针先清零(没用到的保持空)

    explicit Private(TerminalScreen *owner) : q(owner) {}
    ~Private()
    {
        if (vt)
            vterm_free(vt);
    }

    // libvterm 的一格 → 我们的 Cell
    Cell convert(const VTermScreenCell &c) const
    {
        Cell cell;
        if (c.chars[0] == kWideContinuation) {
            cell.width = 0;
            return cell;
        }
        cell.width = c.width;
        for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && c.chars[i]; ++i)
            cell.text += QString::fromUcs4(reinterpret_cast<const char32_t *>(&c.chars[i]), 1);
        VTermColor fg = c.fg;
        VTermColor bg = c.bg;
        if (!VTERM_COLOR_IS_DEFAULT_FG(&fg)) {
            vterm_screen_convert_color_to_rgb(screen, &fg);
            cell.fg = QColor(fg.rgb.red, fg.rgb.green, fg.rgb.blue);
        }
        if (!VTERM_COLOR_IS_DEFAULT_BG(&bg)) {
            vterm_screen_convert_color_to_rgb(screen, &bg);
            cell.bg = QColor(bg.rgb.red, bg.rgb.green, bg.rgb.blue);
        }
        cell.bold = c.attrs.bold;
        cell.italic = c.attrs.italic;
        cell.underline = c.attrs.underline != 0;
        cell.reverse = c.attrs.reverse;
        return cell;
    }

    // ---- 回调 ----
    static int settermprop(VTermProp prop, VTermValue *value, void *user)
    {
        auto *self = static_cast<Private *>(user);
        switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            self->q->m_cursorVisible = value->boolean;
            break;
        case VTERM_PROP_CURSORBLINK:
            self->q->m_cursorBlink = value->boolean;
            break;
        case VTERM_PROP_CURSORSHAPE:
            if (value->number == VTERM_PROP_CURSORSHAPE_UNDERLINE)
                self->q->m_cursorShape = CursorShape::Underline;
            else if (value->number == VTERM_PROP_CURSORSHAPE_BAR_LEFT)
                self->q->m_cursorShape = CursorShape::Bar;
            else
                self->q->m_cursorShape = CursorShape::Block;
            break;
        case VTERM_PROP_ALTSCREEN:
            self->q->m_altScreen = value->boolean;
            break;
        case VTERM_PROP_MOUSE:
            self->q->m_mouseMode = value->number;
            self->q->m_mouseTrackingMove = (value->number == VTERM_PROP_MOUSE_MOVE);
            break;
        case VTERM_PROP_FOCUSREPORT:
            self->q->m_focusReporting = value->boolean;
            break;
        default:
            break;
        }
        return 1;
    }
    static int bell(void *user)
    {
        emit static_cast<Private *>(user)->q->bell();
        return 1;
    }
    // 一行滚出屏幕上方：存进历史
    static int pushline(int cols, const VTermScreenCell *cells, void *user)
    {
        auto *self = static_cast<Private *>(user);
        QList<Cell> line;
        line.reserve(cols);
        for (int i = 0; i < cols; ++i)
            line.append(self->convert(cells[i]));
        self->q->m_history.append(line);
        if (self->q->m_history.size() > kMaxHistory)
            self->q->m_history.removeFirst();
        return 1;
    }
    // 屏幕变高了：从历史里拿最近的一行放回屏幕(只保留文字，颜色回到默认)
    static int popline(int cols, VTermScreenCell *cells, void *user)
    {
        auto *self = static_cast<Private *>(user);
        if (self->q->m_history.isEmpty())
            return 0;
        const QList<Cell> line = self->q->m_history.takeLast();
        VTermColor fg, bg;
        vterm_state_get_default_colors(vterm_obtain_state(self->vt), &fg, &bg);
        for (int i = 0; i < cols; ++i) {
            VTermScreenCell &c = cells[i];
            c = VTermScreenCell{};
            c.fg = fg;
            c.bg = bg;
            c.width = 1;
            if (i < line.size()) {
                const Cell &src = line.at(i);
                if (src.width == 0) {
                    c.chars[0] = kWideContinuation;
                } else {
                    const QList<uint> ucs = src.text.toUcs4();
                    for (int k = 0; k < ucs.size() && k < VTERM_MAX_CHARS_PER_CELL - 1; ++k)
                        c.chars[k] = ucs.at(k);
                    c.width = char(src.width);
                }
            }
        }
        return 1;
    }
    static int clearHistory(void *user)
    {
        static_cast<Private *>(user)->q->m_history.clear();
        return 1;
    }
    // 要发给设备的字节(按键翻出来的、终端自己的应答，比如设备问光标在哪)
    static void output(const char *bytes, size_t len, void *user)
    {
        emit static_cast<Private *>(user)->q->output(QByteArray(bytes, qsizetype(len)));
    }
};

TerminalScreen::TerminalScreen(int rows, int cols, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this))
    , m_rows(rows)
    , m_cols(cols)
{
    d->vt = vterm_new(rows, cols);
    vterm_set_utf8(d->vt, 1);
    vterm_output_set_callback(d->vt, &Private::output, d.get());

    d->screen = vterm_obtain_screen(d->vt);
    d->callbacks.settermprop = &Private::settermprop;
    d->callbacks.bell = &Private::bell;
    d->callbacks.sb_pushline = &Private::pushline;
    d->callbacks.sb_popline = &Private::popline;
    d->callbacks.sb_clear = &Private::clearHistory;
    vterm_screen_set_callbacks(d->screen, &d->callbacks, d.get());
    vterm_screen_enable_altscreen(d->screen, 1);  // vim、top 这类全屏程序用备用屏幕，退出后原来的内容回来
    vterm_screen_enable_reflow(d->screen, true);   // 窗口变宽变窄时，长行重新折行
    vterm_screen_reset(d->screen, 1);
}

// unique_ptr 管着 Private：析构函数写在 .cpp 里，这里 Private 已经定义完整，才能正确释放
TerminalScreen::~TerminalScreen() = default;

void TerminalScreen::resize(int rows, int cols)
{
    rows = qMax(2, rows);
    cols = qMax(10, cols);
    if (rows == m_rows && cols == m_cols)
        return;
    m_rows = rows;
    m_cols = cols;
    vterm_set_size(d->vt, rows, cols);
    vterm_screen_flush_damage(d->screen);
    emit changed();
    emit sizeChanged(rows, cols);
}

void TerminalScreen::feed(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    QByteArray translated;
    bool prevCr = m_lastWasCr;
    if (m_implicitCr && !m_altScreen) {
        for (qsizetype i = 0; i < data.size(); ++i) {
            const char ch = data.at(i);
            if (ch == '\n' && !prevCr) {
                if (translated.isEmpty()) {
                    translated.reserve(data.size() + 16);
                    translated.append(data.constData(), i);
                }
                translated.append("\r\n");
            } else if (!translated.isEmpty()) {
                translated.append(ch);
            }
            prevCr = (ch == '\r');
        }
    } else {
        prevCr = (data.back() == '\r');
    }
    m_lastWasCr = prevCr;
    const QByteArray &bytes = translated.isEmpty() ? data : translated;
    vterm_input_write(d->vt, bytes.constData(), size_t(bytes.size()));
    vterm_screen_flush_damage(d->screen);
    emit changed();
}

void TerminalScreen::reset()
{
    vterm_screen_reset(d->screen, 1);
    m_history.clear();
    m_cursorVisible = true;
    m_cursorShape = CursorShape::Block;
    m_cursorBlink = true;
    m_altScreen = false;
    m_mouseMode = 0;
    m_mouseTrackingMove = false;
    m_focusReporting = false;
    m_lastWasCr = false;
    emit changed();
}

TerminalScreen::Cell TerminalScreen::cell(int row, int col) const
{
    if (col < 0 || col >= m_cols)
        return {};
    if (row < 0) {
        const qsizetype index = m_history.size() + row;  // -1 是最后一行(最新)
        if (index < 0)
            return {};
        const QList<Cell> &line = m_history.at(index);
        return col < line.size() ? line.at(col) : Cell{};
    }
    if (row >= m_rows)
        return {};
    VTermScreenCell c;
    if (!vterm_screen_get_cell(d->screen, VTermPos{row, col}, &c))
        return {};
    return d->convert(c);
}

QString TerminalScreen::lineText(int row) const
{
    QString text;
    for (int col = 0; col < m_cols; ++col) {
        const Cell c = cell(row, col);
        if (c.width == 0)
            continue;
        text += c.text.isEmpty() ? QStringLiteral(" ") : c.text;
    }
    // 去掉行尾空白(Qt 6 没有 trimmedRight，自己从后往前找)
    qsizetype end = text.size();
    while (end > 0 && text.at(end - 1).isSpace())
        --end;
    return text.left(end);
}

QPoint TerminalScreen::cursor() const
{
    VTermPos pos;
    vterm_state_get_cursorpos(vterm_obtain_state(d->vt), &pos);
    return QPoint(pos.col, pos.row);
}

bool TerminalScreen::sendKey(int key, Qt::KeyboardModifiers modifiers, const QString &text)
{
    const bool ctrl = hasCtrl(modifiers);
    const VTermModifier vmod = toVTermModifiers(modifiers);

    // 回车、退格：按设置发(设备各有各的习惯)
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        emit output(m_enter == Enter::CRLF ? QByteArray("\r\n") : m_enter == Enter::LF ? QByteArray("\n") : QByteArray("\r"));
        return true;
    }
    if (key == Qt::Key_Backspace) {
        emit output(m_backspace == Backspace::Bs ? QByteArray("\x08") : QByteArray("\x7f"));
        return true;
    }

    // 功能键：交给 libvterm 翻(它知道光标键模式这些细节，比如 vim 里方向键发的不一样)
    VTermKey vkey = VTERM_KEY_NONE;
    switch (key) {
    case Qt::Key_Tab: vkey = VTERM_KEY_TAB; break;
    case Qt::Key_Backtab: vkey = VTERM_KEY_TAB; break;  // Shift+Tab：带着 Shift 发
    case Qt::Key_Escape: vkey = VTERM_KEY_ESCAPE; break;
    case Qt::Key_Up: vkey = VTERM_KEY_UP; break;
    case Qt::Key_Down: vkey = VTERM_KEY_DOWN; break;
    case Qt::Key_Left: vkey = VTERM_KEY_LEFT; break;
    case Qt::Key_Right: vkey = VTERM_KEY_RIGHT; break;
    case Qt::Key_Insert: vkey = VTERM_KEY_INS; break;
    case Qt::Key_Delete: vkey = VTERM_KEY_DEL; break;
    case Qt::Key_Home: vkey = VTERM_KEY_HOME; break;
    case Qt::Key_End: vkey = VTERM_KEY_END; break;
    case Qt::Key_PageUp: vkey = VTERM_KEY_PAGEUP; break;
    case Qt::Key_PageDown: vkey = VTERM_KEY_PAGEDOWN; break;
    default:
        if (key >= Qt::Key_F1 && key <= Qt::Key_F12)
            vkey = VTermKey(VTERM_KEY_FUNCTION(key - Qt::Key_F1 + 1));
        break;
    }
    if (vkey != VTERM_KEY_NONE) {
        vterm_keyboard_key(d->vt, vkey, vmod);
        return true;
    }

    // Ctrl+Space / Ctrl+^ / Ctrl+_ 标准控制字符
    if (ctrl) {
        if (key == Qt::Key_Space) {
            emit output((vmod & VTERM_MOD_ALT) ? QByteArray("\x1b\x00", 2) : QByteArray(1, '\0'));
            return true;
        }
        if (key == Qt::Key_AsciiCircum) {
            emit output((vmod & VTERM_MOD_ALT) ? QByteArray("\x1b\x1e", 2) : QByteArray(1, '\x1e'));
            return true;
        }
        if (key == Qt::Key_Underscore) {
            emit output((vmod & VTERM_MOD_ALT) ? QByteArray("\x1b\x1f", 2) : QByteArray(1, '\x1f'));
            return true;
        }
    }

    // Ctrl + 字母 / 符号：按键码翻(Ctrl+C → 0x03)。输入的文字在不同系统上不一定可靠
    if (ctrl && ((key >= Qt::Key_A && key <= Qt::Key_Z) || key == Qt::Key_BracketLeft || key == Qt::Key_Backslash
                 || key == Qt::Key_BracketRight || key == Qt::Key_At)) {
        const uint32_t c = (key >= Qt::Key_A && key <= Qt::Key_Z) ? uint32_t('a' + (key - Qt::Key_A)) : uint32_t(key);
        vterm_keyboard_unichar(d->vt, c, VTermModifier(int(vmod) & ~VTERM_MOD_SHIFT));
        return true;
    }

    // 普通文字(包括中文输入法打出来的)：一个字一个字交给 libvterm(Shift 已经体现在字里了)
    if (!text.isEmpty() && text.at(0).isPrint()) {
        for (const char32_t c : text.toUcs4())
            vterm_keyboard_unichar(d->vt, uint32_t(c), VTermModifier(int(vmod) & ~VTERM_MOD_SHIFT));
        return true;
    }
    return false;
}

void TerminalScreen::sendText(const QString &text)
{
    // 粘贴：换行统一换成回车键发的东西，其余原样(UTF-8)；若设备开启了 bracketed paste 会自动加 \x1b[200~ ... \x1b[201~
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QByteArray enter = m_enter == Enter::CRLF ? QByteArray("\r\n") : m_enter == Enter::LF ? QByteArray("\n") : QByteArray("\r");
    QByteArray bytes;
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (i > 0)
            bytes += enter;
        bytes += lines.at(i).toUtf8();
    }
    if (!bytes.isEmpty()) {
        vterm_keyboard_start_paste(d->vt);
        emit output(bytes);
        vterm_keyboard_end_paste(d->vt);
    }
}

void TerminalScreen::sendMouseMove(int row, int col, Qt::KeyboardModifiers modifiers)
{
    if (!m_mouseMode)
        return;
    row = qBound(0, row, m_rows - 1);
    col = qBound(0, col, m_cols - 1);
    vterm_mouse_move(d->vt, row, col, toVTermModifiers(modifiers));
}

void TerminalScreen::sendMouseButton(int button, bool pressed, Qt::KeyboardModifiers modifiers)
{
    if (!m_mouseMode)
        return;
    vterm_mouse_button(d->vt, button, pressed, toVTermModifiers(modifiers));
}

void TerminalScreen::sendFocus(bool focused)
{
    if (!m_focusReporting)
        return;
    emit output(focused ? QByteArray("\x1b[I") : QByteArray("\x1b[O"));
}

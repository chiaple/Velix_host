#pragma once

#include <QElapsedTimer>
#include <QFont>
#include <QPointer>
#include <QWidget>

#include "data/terminalscreen.h"

class QScrollBar;
class QTimer;

// 终端显示控件：把 TerminalScreen 的字符格子画出来，键盘、鼠标、输入法都像真实终端一样交给它处理。
//
//   - 等宽字体，一格一个字符；中文占两格
//   - 颜色与光标样式：支持 ANSI / 256 色 / 真彩色、方块/下划线/竖线光标（DECSCUSR）、闪烁、备用屏幕、括号粘贴、焦点报告、鼠标报告
//   - 滚轮往上翻历史(带垂直滚动条，翻看历史时新输出保持视口锚定；在 less/vim 等备用屏幕里滚轮映射为方向键)
//   - 鼠标拖动/双击选词/三击选行；按住 Shift 可绕过远端鼠标报告进行本地选择
//   - 复制：macOS ⌘C，其他系统 Ctrl+Shift+C / Ctrl+Insert；粘贴：⌘V / Ctrl+Shift+V / Shift+Insert
//
// 多个终端控件可以同时显示同一个 TerminalScreen。行列数只有一份：
// 跟着"正在用的那个"(最后获得焦点的)窗口的大小走，另一个照着显示，放不下的部分裁掉
class TerminalView : public QWidget
{
    Q_OBJECT

public:
    // 在终端底部浮出一行提示，几秒后消失(「未连接设备」「已断开」这类)。
    // 不写进终端屏幕：写进去会打乱 vim、Claude Code 这类程序自己画的界面
    void showNotice(const QString &text);

    explicit TerminalView(TerminalScreen *screen, QWidget *parent = nullptr);
    ~TerminalView() override;

    TerminalScreen *screen() const { return m_screen.data(); }
    bool hasSelection() const;
    void copySelection();
    void pasteClipboard();
    void selectAll();
    void clearSelection();
    void scrollToBottom();

signals:
    void focusChanged(bool focused);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    bool event(QEvent *event) override;           // 抢在快捷键前面拿到按键(见 .cpp)
    bool focusNextPrevChild(bool next) override;  // Tab 键留给终端(补全)，不用来切换焦点

private:
    void onScreenChanged();
    void syncScrollBar();
    void updateBlinkTimer();
    void resetCursorBlink();
    void scrollBy(int deltaLines);
    void takeSizeIfNeeded(bool force);  // 该不该由这个窗口决定终端行列数(见 .cpp)
    void applySize();  // 按自己的大小改终端的行列数
    QSize cellSize() const;
    // 窗口坐标 → 屏幕内相对格子 (col ∈ [0, cols-1], row ∈ [0, rows-1])
    QPoint screenCellAt(const QPoint &pos) const;
    // 窗口坐标 → 绝对行格子 (col, absRow；历史从 -historySize 开始，屏幕从 0 开始)
    QPoint cellAt(const QPoint &pos) const;
    int topRow() const;  // 现在最上面显示的是哪一行(绝对行)
    QString selectedText() const;
    bool isSelected(int row, int col) const;

    QPointer<TerminalScreen> m_screen;
    QFont m_font;
    QSize m_cellSize;
    int m_ascent = 0;
    QScrollBar *m_scrollBar = nullptr;
    bool m_syncingScrollBar = false;
    int m_scroll = 0;           // 往上翻了多少行(0 = 在最底下)
    int m_lastHistorySize = 0;  // 上次重绘时的历史行数，用于往上翻看时锚定视口
    QString m_preedit;          // 输入法正在组合的拼音/字符
    QString m_notice;
    QElapsedTimer m_noticeShown;
    QElapsedTimer m_sizeShown;  // 行列数变了以后在中间显示一会儿「列 × 行」(跟 iTerm 一样)，对照服务器上的 stty size
    QTimer *m_blinkTimer = nullptr;
    bool m_cursorPhaseOn = true;
    QPoint m_selStart{0, 0};  // 选中范围(x 列、y 绝对行)
    QPoint m_selEnd{0, 0};
    bool m_hasSelection = false;
    bool m_selecting = false;
    QElapsedTimer m_doubleClickTimer;
    int m_lastDoubleClickRow = 0;
};

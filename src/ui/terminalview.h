#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QWidget>

#include "data/terminalscreen.h"

// 终端显示控件：把 TerminalScreen 的字符格子画出来，键盘输入交给它翻成字节发给设备。
//
//   - 等宽字体，一格一个字符；中文占两格
//   - 颜色：设备指定的颜色照用；默认的文字 / 背景颜色从主题取(Theme::color)
//   - 光标：有焦点时是实心块，没焦点时是空心框
//   - 滚轮往上翻历史，有新输出不会把你拉回最底下；打字会回到最底下
//   - 鼠标拖动选中，复制：macOS ⌘C，其他系统 Ctrl+Shift+C；粘贴：⌘V / Ctrl+Shift+V
//     (Ctrl+C 要留给设备当"中断"，所以 Windows / Linux 上复制粘贴要多按一个 Shift，跟系统自带的终端一样)
//
// 侧边栏的命令行和工作台的命令行控件可以同时显示同一个 TerminalScreen。行列数只有一份：
// 跟着"正在用的那个"(最后获得焦点的)窗口的大小走，另一个照着显示，放不下的部分裁掉
class TerminalView : public QWidget
{
    Q_OBJECT

public:
    // 在终端底部浮出一行提示，几秒后消失(「未连接，没有发送」「已断开」这类)。
    // 不写进终端屏幕：写进去会打乱 vim、Claude Code 这类程序自己画的界面
    void showNotice(const QString &text);

    explicit TerminalView(TerminalScreen *screen, QWidget *parent = nullptr);
    ~TerminalView() override;

    TerminalScreen *screen() const { return m_screen.data(); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    bool event(QEvent *event) override;           // 抢在快捷键前面拿到按键(见 .cpp)
    bool focusNextPrevChild(bool next) override;  // Tab 键留给终端(补全)，不用来切换焦点

private:
    void takeSizeIfNeeded(bool force);  // 该不该由这个窗口决定终端行列数(见 .cpp)
    void applySize();  // 按自己的大小改终端的行列数
    QSize cellSize() const;
    // 窗口坐标 → (行, 列)。行是"绝对行"：历史从 -historySize 开始，屏幕从 0 开始
    QPoint cellAt(const QPoint &pos) const;
    int topRow() const;  // 现在最上面显示的是哪一行(绝对行)
    QString selectedText() const;
    bool isSelected(int row, int col) const;
    void copySelection();

    QPointer<TerminalScreen> m_screen;
    QFont m_font;
    int m_scroll = 0;       // 往上翻了多少行(0 = 在最底下)
    QString m_notice;
    QElapsedTimer m_noticeShown;
    QElapsedTimer m_sizeShown;  // 行列数变了以后在中间显示一会儿「列 × 行」(跟 iTerm 一样)，对照服务器上的 stty size
    QPoint m_selStart{0, 0};  // 选中范围(x 列、y 绝对行)；起点等于终点 = 没选中
    QPoint m_selEnd{0, 0};
    bool m_selecting = false;
};

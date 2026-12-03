#pragma once

#include <QFrame>
#include <QPointer>

class CommandRegistry;
class QLabel;
class QLineEdit;
class QListWidget;

// 命令面板(#9 第 2 阶段，跟 VS Code 的 Ctrl+Shift+P 一样)：主窗口顶部居中弹出，
// 输入即按名字搜 CommandRegistry 里的命令，↑↓ 选、回车执行、Esc 或点外面关闭。
// 不输入时最近用过的排在最前面。
class CommandPalette : public QFrame
{
    Q_OBJECT
public:
    CommandPalette(CommandRegistry *registry, QWidget *window);

    void popUp(const QString &text = {});
    QLineEdit *input() const { return m_input; }
    QListWidget *list() const { return m_list; }
    // 执行当前选中的那条(没有就什么也不做)。返回是否执行了
    bool activateCurrent();

    static constexpr int kMaxVisibleRows = 12;

signals:
    void hidden();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void refresh();
    void reposition();
    void moveSelection(int delta);

    CommandRegistry *m_registry = nullptr;
    QLineEdit *m_input = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_empty = nullptr;
    QPointer<QWidget> m_previousFocus;  // 关掉后焦点还回去(终端里打字的接着打)
};

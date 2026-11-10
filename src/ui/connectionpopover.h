#pragma once

#include <QFrame>
#include <QPushButton>

// 工具栏上的「连接」按钮：「串口 · COM3 · 115200 ⌄」，宽度固定，放不下的末尾写「…」(完整的在悬停提示里)。
// 不管选哪种连接方式，工具栏都一样长，右边的「协议」「录制」不跟着左右跳
class ConnectionChip : public QPushButton
{
    Q_OBJECT

public:
    explicit ConnectionChip(QWidget *parent = nullptr);
    void setFullText(const QString &text);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;  // 右边画下拉箭头

private:
    void updateElided();
    QString m_fullText;
};

// 点「连接」按钮弹出的卡片：连接方式、这种方式的参数、连接 / 断开按钮。
// 是主窗口里的一个子控件(不是单独的弹出窗口)：参数里的下拉框、⚙ 打开的对话框、选文件窗口都能正常用，
// 点卡片外面(主窗口里别的地方)或者按 Esc 收起
class ConnectionPopover : public QFrame
{
    Q_OBJECT

public:
    explicit ConnectionPopover(QWidget *window);
    void popUp(QWidget *anchor);  // 在 anchor 下面弹出
    void reposition();            // 内容变了(换连接方式)：重新算大小、位置

signals:
    void hidden();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    QWidget *m_anchor = nullptr;
};

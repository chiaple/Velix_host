#pragma once

#include <QLabel>

// 一行文字，放不下时末尾变成「…」，完整的文字在悬停提示里。
// 侧边栏的小卡片(指令、文件、变量)用它：普通 QLabel 按整段文字的宽度要地方，名字一长整个列表被撑得
// 比侧边栏还宽，右边的按钮被裁掉；没有空格的长名字(文件名、变量名)折行也折不开
class ElidedLabel : public QLabel
{
public:
    explicit ElidedLabel(const QString &text = {}, QWidget *parent = nullptr);

    void setFullText(const QString &text);  // 改文字用这个(QLabel::setText 设的是截过的)
    QString fullText() const { return m_full; }

    QSize sizeHint() const override;         // 空间够时按整段文字的宽度，不截
    QSize minimumSizeHint() const override;  // 最窄只要放得下一个字加「…」

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void updateText();
    QString m_full;
};

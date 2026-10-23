#pragma once

#include <QFrame>

class QHBoxLayout;
class QLabel;
class QVBoxLayout;

// 工作台里的一块控件：上面是标题栏(标题 + 子类自己的按钮 + 关闭)，下面是内容。
// 波形图是第一种，以后的数值显示、仪表盘、滑条、按钮等都继承它，
// 工作台只认 Tile，不关心具体是哪一种
class Tile : public QFrame
{
    Q_OBJECT

public:
    explicit Tile(const QString &title, QWidget *parent = nullptr);

    QString title() const;
    void setTitle(const QString &title);

signals:
    void closeRequested(Tile *tile);

protected:
    // protected：只有子类能调用，外面用不到
    void addHeaderWidget(QWidget *widget);  // 放在标题栏右侧、关闭按钮左边
    void setContent(QWidget *content);

private:
    QLabel *m_title;
    QHBoxLayout *m_header;
    QVBoxLayout *m_layout;
};

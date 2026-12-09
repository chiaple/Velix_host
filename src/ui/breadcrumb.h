#pragma once

#include <QStringList>
#include <QWidget>

class QLabel;
class QToolButton;

// 可点击的路径(像 Windows 资源管理器的地址栏)：「根 › 一级 › 二级」，点哪一段就到哪一层。
// 放不下时中间几级收进「…」菜单，最后一段(当前位置)总显示，太长就省略。
// 也可以只显示一句不能点的文字(搜索结果、收藏这类不在某个文件夹里的时候)
class Breadcrumb : public QWidget
{
    Q_OBJECT

public:
    explicit Breadcrumb(QWidget *parent = nullptr);

    void setPath(const QString &root, const QStringList &segments);
    void setText(const QString &text);
    // 整条路径的文字(「根 / 一级 / 二级」或那句文字)
    QString text() const;
    // 拖放悬停时对应哪一层(根为 0，找不到可见按钮返回 -1)与高亮设置
    int depthAt(const QPoint &pos) const;
    void setDropDepth(int depth);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    // depth：0 是根，n 是前 n 段
    void activated(int depth);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void clear();
    void relayout();

    QStringList m_names;  // 根 + 各段；只显示文字时为空
    QList<QToolButton *> m_buttons;
    QList<QLabel *> m_separators;
    QToolButton *m_more;
    QLabel *m_plain;
};

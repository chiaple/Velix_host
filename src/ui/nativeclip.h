#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QRect>

#include <functional>

class QWidget;

// 原生视图(网页)不受外层的裁剪：外层不是原生视图时，工作台滚动后网页会盖到标签栏、状态栏上。
// 这个类跟着各层外层的移动、大小变化，算出 target 还能看见的部分(target 自己的坐标)，变了就回调，
// 由各平台的网页容器按它裁剪原生视图
class NativeClipWatcher : public QObject
{
public:
    using Apply = std::function<void(const QRect &visible)>;
    NativeClipWatcher(QWidget *target, Apply apply);

    static QRect visibleRect(const QWidget *target);
    void refresh();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void watchAncestors();

    QPointer<QWidget> m_target;
    Apply m_apply;
    QList<QPointer<QWidget>> m_watched;
    QRect m_last;
    bool m_hasLast = false;
};

#pragma once

#include <QJsonValue>
#include <QObject>
#include <QString>

// 扩展(#9)的面板 / 控件页面跟扩展宿主之间传消息的总线。
// 页面(侧边栏面板 AppPluginHostWidget、工作台控件 CustomTile)散在界面各处，由侧边栏、工作台按需创建，
// 不经过主窗口；所以它们都连到这一个对象上，主窗口把它跟 Extension::Host 接起来(mainwindow_extensions.cpp)。
// ID 是面板 ID / 控件类型；不是扩展的页面发的消息，宿主不认识，直接丢掉
namespace ExtensionPages {

class Hub : public QObject
{
    Q_OBJECT
signals:
    void pageOpened(const QString &id);                                // 页面载入了
    void messageFromPage(const QString &id, const QJsonValue &data);  // 页面 velix.extension.postMessage
    void messageToPage(const QString &id, const QJsonValue &data);    // 扩展 velix.views.postMessage
};

Hub *hub();

} // namespace ExtensionPages

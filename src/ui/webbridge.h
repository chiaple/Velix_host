#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

class ChannelStore;

// 网页(扩展的侧边栏面板)跟软件之间的桥：页面载入时注入的 window.velix 脚本，
// 以及之后推给页面的通道、主题、请求结果。数据都转成 JSON 交给页面
class WebBridge
{
public:
    static QJsonArray snapshotChannels(const ChannelStore *store);
    static QJsonObject snapshotChannelStats(const ChannelStore *store);
    static QJsonArray snapshotChannelHistory(const ChannelStore *store, const QJsonValue &nameOrIndex, int maxPoints,
                                             int *resolvedIndex = nullptr, QString *resolvedName = nullptr,
                                             QString *resolvedUnit = nullptr);
    static QJsonObject snapshotThemeColors();
    static QString buildCssVarsScript(const QJsonObject &themeColors, bool isDark);
    static QString buildDispatchScript(const QString &type, const QJsonValue &payload);
    static QString buildResolveScript(const QString &reqId, const QJsonValue &result, const QString &error = QString());
    // pageId 是页面的 ID(扩展面板的 ID)；permissions 决定页面能拿到哪些初始数据
    static QString buildBootstrapScript(const QString &pageId, const QStringList &permissions,
                                        const QJsonObject &themeColors, bool isDark, const QJsonObject &settings,
                                        const QJsonArray &channels, const QJsonObject &connectionState = QJsonObject(),
                                        const QJsonObject &timeWindowState = QJsonObject(),
                                        const QJsonObject &channelStats = QJsonObject(),
                                        const QJsonArray &files = QJsonArray());
};

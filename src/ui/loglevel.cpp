#include "ui/loglevel.h"

#include <QCoreApplication>
#include <QHash>

#include "ui/theme.h"

namespace LogLevel {

QColor color(const QString &level)
{
    static const QHash<QString, QString> keys = {
        {QStringLiteral("success"), QStringLiteral("success")}, {QStringLiteral("error"), QStringLiteral("danger")},
        {QStringLiteral("warning"), QStringLiteral("warning")}, {QStringLiteral("blue"), QStringLiteral("logBlue")},
        {QStringLiteral("cyan"), QStringLiteral("logCyan")},    {QStringLiteral("purple"), QStringLiteral("logPurple")},
        {QStringLiteral("pink"), QStringLiteral("logPink")},    {QStringLiteral("gray"), QStringLiteral("logGray")},
    };
    if (keys.contains(level))
        return Theme::color(keys.value(level));
    if (level.startsWith(QLatin1Char('#'))) {  // 用户在调色板里自己选的
        const QColor custom(level);
        if (custom.isValid())
            return custom;
    }
    return Theme::color(QStringLiteral("automationLog"));
}

QList<QPair<QString, QString>> choices()
{
    return {{QStringLiteral("success"), QCoreApplication::translate("ConsolePanel", "绿色(成功)")}, {QStringLiteral("error"), QCoreApplication::translate("ConsolePanel", "红色(错误)")},
            {QStringLiteral("warning"), QCoreApplication::translate("ConsolePanel", "橙色(警告)")}, {QStringLiteral("blue"), QCoreApplication::translate("ConsolePanel", "蓝色")},
            {QStringLiteral("cyan"), QCoreApplication::translate("ConsolePanel", "青色")},           {QStringLiteral("purple"), QCoreApplication::translate("ConsolePanel", "紫色")},
            {QStringLiteral("pink"), QCoreApplication::translate("ConsolePanel", "粉色")},           {QStringLiteral("gray"), QCoreApplication::translate("ConsolePanel", "灰色")}};
}

} // namespace LogLevel

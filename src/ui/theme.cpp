#include "ui/theme.h"

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPalette>
#include <QRegularExpression>
#include <QSettings>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QWidget>

namespace Theme {

namespace {

const QString kSettingsKey = QStringLiteral("appearance");

// 这几个变量只在这个文件里用，相当于 C 里的 static 全局变量
QApplication *g_app = nullptr;
Settings g_settings;
QHash<QString, QColor> g_current;  // 现在这套配色里每个颜色的最终值(默认值 + 用户改过的)

QString modeName(Mode mode)
{
    switch (mode) {
    case Mode::Light:
        return QStringLiteral("light");
    case Mode::System:
        return QStringLiteral("system");
    case Mode::Dark:
        break;
    }
    return QStringLiteral("dark");
}

// 颜色存进 JSON：不透明的写 #rrggbb，半透明的写 #aarrggbb
QString colorName(const QColor &color)
{
    return color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb);
}

// 颜色写进样式表：不透明的写 #rrggbb，半透明的写 rgba(r, g, b, 0.15)(样式表不认 #aarrggbb)
QString cssColor(const QColor &color)
{
    if (color.alpha() == 255)
        return color.name(QColor::HexRgb);
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(QString::number(color.alphaF(), 'g', 2));
}

QHash<QString, QColor> colorsFromJson(const QJsonObject &json)
{
    QHash<QString, QColor> colors;
    for (auto it = json.begin(); it != json.end(); ++it) {
        const QColor color = QColor::fromString(it.value().toString());
        if (color.isValid())
            colors.insert(it.key(), color);
    }
    return colors;
}

QJsonObject colorsToJson(const QHash<QString, QColor> &colors)
{
    QJsonObject json;
    for (auto it = colors.begin(); it != colors.end(); ++it)
        json.insert(it.key(), colorName(it.value()));
    return json;
}

// 按现在的设置算出每个颜色的最终值，套上调色板和样式表
void rebuild()
{
    const bool dark = isDark();
    const QHash<QString, QColor> &overrides = dark ? g_settings.dark : g_settings.light;
    g_current.clear();
    for (const ColorInfo &info : colorInfos())
        g_current.insert(info.key, overrides.value(info.key, dark ? info.dark : info.light));

    if (!g_app)
        return;

    // 调色板：样式表没覆盖到的地方(右键菜单、选中文字、禁用状态)用这里的颜色
    QPalette palette;
    palette.setColor(QPalette::Window, color(QStringLiteral("windowBg")));
    palette.setColor(QPalette::WindowText, color(QStringLiteral("text")));
    palette.setColor(QPalette::Base, color(QStringLiteral("inputBg")));
    palette.setColor(QPalette::AlternateBase, color(QStringLiteral("surfaceBg")));
    palette.setColor(QPalette::Text, color(QStringLiteral("text")));
    palette.setColor(QPalette::Button, color(QStringLiteral("buttonBg")));
    palette.setColor(QPalette::ButtonText, color(QStringLiteral("text")));
    palette.setColor(QPalette::Highlight, color(QStringLiteral("accent")));
    palette.setColor(QPalette::HighlightedText, color(QStringLiteral("onAccent")));
    palette.setColor(QPalette::ToolTipBase, color(QStringLiteral("buttonBg")));
    palette.setColor(QPalette::ToolTipText, color(QStringLiteral("text")));
    palette.setColor(QPalette::PlaceholderText, color(QStringLiteral("disabledText")));
    palette.setColor(QPalette::Link, color(QStringLiteral("accent")));

    const QColor disabled = color(QStringLiteral("disabledText"));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
    g_app->setPalette(palette);

    // 样式表：把 @名字 换成颜色。":/" 开头的路径是编进程序里的资源文件(见 CMakeLists.txt 的 qt_add_resources)
    QFile file(QStringLiteral(":/style/theme.qss"));
    if (!file.open(QIODevice::ReadOnly))
        return;
    QString qss = QString::fromUtf8(file.readAll());
    // 正则表达式：@ 后面跟一串字母数字，比如 @accentHover。整串一起换，不会把 @accentHover 当成 @accent + Hover
    static const QRegularExpression token(QStringLiteral("@([A-Za-z0-9]+)"));
    QString result;
    qsizetype last = 0;
    for (const QRegularExpressionMatch &match : token.globalMatch(qss)) {
        result += QStringView(qss).mid(last, match.capturedStart() - last);
        result += cssColor(color(match.captured(1)));
        last = match.capturedEnd();
    }
    result += QStringView(qss).mid(last);
    // 重新设样式表时，Qt 会把所有控件重新套一遍样式、重画一遍
    g_app->setStyleSheet(result);

    emit notifier()->changed();
}

} // namespace

const QList<ColorInfo> &colorInfos()
{
    // 函数里的 static 变量：第一次调用时读一次文件，以后直接用(像单片机里只初始化一次的查找表)
    static const QList<ColorInfo> infos = [] {
        QList<ColorInfo> list;
        QFile file(QStringLiteral(":/style/colors.json"));
        if (!file.open(QIODevice::ReadOnly))
            return list;
        const QJsonArray groups = QJsonDocument::fromJson(file.readAll()).object().value("groups").toArray();
        for (const QJsonValue &groupValue : groups) {
            const QJsonObject group = groupValue.toObject();
            const QString groupName = group.value("name").toString();
            for (const QJsonValue &colorValue : group.value("colors").toArray()) {
                const QJsonObject entry = colorValue.toObject();
                list.append({entry.value("key").toString(), entry.value("label").toString(), groupName,
                             QColor::fromString(entry.value("dark").toString()),
                             QColor::fromString(entry.value("light").toString())});
            }
        }
        return list;
    }();
    return infos;
}

QJsonObject Settings::toJson() const
{
    return {{"mode", modeName(mode)}, {"dark", colorsToJson(dark)}, {"light", colorsToJson(light)}};
}

Settings Settings::fromJson(const QJsonObject &json)
{
    Settings settings;
    const QString mode = json.value("mode").toString();
    if (mode == QLatin1String("light"))
        settings.mode = Mode::Light;
    else if (mode == QLatin1String("system"))
        settings.mode = Mode::System;
    settings.dark = colorsFromJson(json.value("dark").toObject());
    settings.light = colorsFromJson(json.value("light").toObject());
    return settings;
}

void apply(QApplication &app)
{
    g_app = &app;
    // Fusion 是 Qt 自带的跨平台风格，每个系统上画出来都一样，样式表在它上面效果最稳定。
    // macOS 原生风格会忽略一部分样式表规则，混着用反而难看
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    const QByteArray saved = QSettings().value(kSettingsKey).toByteArray();
    g_settings = Settings::fromJson(QJsonDocument::fromJson(saved).object());
    rebuild();

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // 系统切换了深色 / 浅色(macOS 的「外观」设置，或者到点自动切换)：选了「跟随系统」就跟着重新套一遍
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &app, [] {
        if (g_settings.mode == Mode::System)
            rebuild();
    });
#endif
}

Settings settings()
{
    return g_settings;
}

void setSettings(const Settings &settings, bool save)
{
    g_settings = settings;
    if (save)
        QSettings().setValue(kSettingsKey, QJsonDocument(settings.toJson()).toJson(QJsonDocument::Compact));
    rebuild();
}

bool isDark()
{
    if (g_settings.mode != Mode::System)
        return g_settings.mode == Mode::Dark;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
#else
    return true;
#endif
}

QColor color(const QString &key)
{
    if (g_current.isEmpty())
        rebuild();  // 还没 apply 就有人要颜色(比如单独测试某个控件)：先按默认值算一遍
    return g_current.value(key, QColor(Qt::magenta));
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

void repolish(QWidget *widget)
{
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

void repolishTree(QWidget *widget)
{
    repolish(widget);
    for (QWidget *child : widget->findChildren<QWidget *>())
        repolish(child);
}

} // namespace Theme

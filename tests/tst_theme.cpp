// 外观设置的读取：用过已撤掉的「风格」(科幻 HUD)的设置，读回来是默认风格下用户调的颜色；背景日志的设置
#include <QJsonObject>
#include <QTest>

#include "ui/theme.h"

class TestTheme : public QObject
{
    Q_OBJECT
private slots:
    void plainSettings();
    void settingsFromRemovedStyle();
    void backgroundLogSettings();
};

void TestTheme::plainSettings()
{
    const QJsonObject json{{"mode", "dark"}, {"dark", QJsonObject{{"accent", "#112233"}}}};
    const Theme::Settings settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#112233")));
}

void TestTheme::settingsFromRemovedStyle()
{
    // 选着 HUD 时存的：dark 是 HUD 下调的，默认风格调的在 otherStyles.default
    QJsonObject json{{"mode", "dark"},
                     {"style", "hud"},
                     {"dark", QJsonObject{{"accent", "#ff00ff"}}},
                     {"otherStyles", QJsonObject{{"default", QJsonObject{{"dark", QJsonObject{{"accent", "#112233"}}},
                                                                         {"light", QJsonObject{}}}}}}};
    Theme::Settings settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#112233")));

    // 默认风格下从没调过颜色：HUD 下调的也不带过来，全用默认颜色
    json.remove("otherStyles");
    settings = Theme::Settings::fromJson(json);
    QVERIFY(settings.dark.isEmpty());

    // 选着默认风格时存的：照常读 dark
    json.insert("style", "default");
    settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#ff00ff")));
}

// 背景日志：存进去读出来一样；老设置没有这一项是关着的；不透明度超范围夹回来
void TestTheme::backgroundLogSettings()
{
    Theme::Settings settings;
    QVERIFY(!Theme::Settings::fromJson(QJsonObject{{"mode", "dark"}}).backgroundLog);
    settings.backgroundLog = true;
    settings.backgroundLogDetailed = true;
    settings.backgroundLogOpacity = 40;
    settings.backgroundLogHacker = true;
    const Theme::Settings back = Theme::Settings::fromJson(settings.toJson());
    QVERIFY(back.backgroundLog);
    QVERIFY(back.backgroundLogDetailed);
    QCOMPARE(back.backgroundLogOpacity, 40);
    QVERIFY(back.backgroundLogHacker);
    QVERIFY(!Theme::Settings::fromJson(QJsonObject{}).backgroundLogHacker);  // 老设置：普通风格
    const Theme::Settings clamped =
        Theme::Settings::fromJson(QJsonObject{{"backgroundLog", QJsonObject{{"enabled", true}, {"opacity", 500}}}});
    QCOMPARE(clamped.backgroundLogOpacity, 80);
}

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"

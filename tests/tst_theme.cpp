// 外观设置的读取：用过已撤掉的「风格」(科幻 HUD)的设置，读回来是默认风格下用户调的颜色
#include <QJsonObject>
#include <QTest>

#include "ui/theme.h"

class TestTheme : public QObject
{
    Q_OBJECT
private slots:
    void plainSettings();
    void settingsFromRemovedStyle();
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

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"

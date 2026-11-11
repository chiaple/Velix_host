// 界面风格：styles.json 读得出来、颜色的优先级(用户改的 → 风格的 → colors.json)、
// 换风格时用户改的颜色各记各的、旧设置读进来是默认风格、样式表的圆角换掉并叠上风格自己的样式表
#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTest>

#include "ui/theme.h"

class TestTheme : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void registry();
    void colorPriority();
    void switchKeepsColors();
    void oldSettings();
    void styleSheet();
};

void TestTheme::initTestCase()
{
    // 不读开发者自己电脑上的设置
    QApplication::setOrganizationName(QStringLiteral("VelixTest"));
    QApplication::setApplicationName(QStringLiteral("tst_theme"));
}

void TestTheme::registry()
{
    const QList<Theme::StyleInfo> &styles = Theme::styles();
    QVERIFY(styles.size() >= 2);
    QCOMPARE(styles.first().key, QStringLiteral("default"));
    const Theme::StyleInfo &hud = Theme::styleInfo(QStringLiteral("hud"));
    QCOMPARE(hud.key, QStringLiteral("hud"));
    QCOMPARE(hud.radius, 0);
    QVERIFY(hud.cornerMarks && hud.backdrop);
    QCOMPARE(Theme::styleInfo(QStringLiteral("nope")).key, QStringLiteral("default"));

    // 风格里写的颜色名字都要在 colors.json 里登记过(写错了就永远用不上)
    QSet<QString> known;
    for (const Theme::ColorInfo &info : Theme::colorInfos())
        known.insert(info.key);
    for (const Theme::StyleInfo &style : styles) {
        for (const QString &key : style.dark.keys())
            QVERIFY2(known.contains(key), qPrintable(style.key + " dark " + key));
        for (const QString &key : style.light.keys())
            QVERIFY2(known.contains(key), qPrintable(style.key + " light " + key));
    }
}

void TestTheme::colorPriority()
{
    const QString hud = QStringLiteral("hud");
    // 风格写了的用风格的，没写的用 colors.json 的
    QCOMPARE(Theme::resolvedColor(QStringLiteral("accent"), {}, true, hud), QColor(QStringLiteral("#b9a8ff")));
    QCOMPARE(Theme::resolvedColor(QStringLiteral("accent"), {}, true), QColor(QStringLiteral("#3b82f6")));
    QCOMPARE(Theme::resolvedColor(QStringLiteral("logBlue"), {}, true, hud),
             Theme::resolvedColor(QStringLiteral("logBlue"), {}, true));
    // 用户改过的最优先
    const QHash<QString, QColor> overrides{{QStringLiteral("accent"), QColor(Qt::green)}};
    QCOMPARE(Theme::resolvedColor(QStringLiteral("accent"), overrides, true, hud), QColor(Qt::green));
}

void TestTheme::switchKeepsColors()
{
    Theme::Settings settings;
    settings.dark.insert(QStringLiteral("accent"), QColor(Qt::green));
    settings.setStyle(QStringLiteral("hud"));
    QCOMPARE(settings.style, QStringLiteral("hud"));
    QVERIFY(settings.dark.isEmpty());  // 科幻风格还没改过颜色：用它自己的默认值
    settings.dark.insert(QStringLiteral("text"), QColor(Qt::yellow));

    // 存一下再读回来，换回默认风格：原来改的绿色还在；再换回去，黄色也还在
    Theme::Settings loaded = Theme::Settings::fromJson(settings.toJson());
    QCOMPARE(loaded.style, QStringLiteral("hud"));
    QCOMPARE(loaded.dark.value(QStringLiteral("text")), QColor(Qt::yellow));
    loaded.setStyle(QStringLiteral("default"));
    QCOMPARE(loaded.dark.value(QStringLiteral("accent")), QColor(Qt::green));
    QVERIFY(!loaded.dark.contains(QStringLiteral("text")));
    loaded.setStyle(QStringLiteral("hud"));
    QCOMPARE(loaded.dark.value(QStringLiteral("text")), QColor(Qt::yellow));
    // 换成不认识的风格 = 默认风格
    loaded.setStyle(QStringLiteral("nope"));
    QCOMPARE(loaded.style, QStringLiteral("default"));
}

void TestTheme::oldSettings()
{
    // 加风格之前存的设置：没有 style，就是默认风格，改过的颜色照旧
    const QJsonObject old{{"mode", "dark"}, {"dark", QJsonObject{{"accent", "#00ff00"}}}};
    const Theme::Settings settings = Theme::Settings::fromJson(old);
    QCOMPARE(settings.style, QStringLiteral("default"));
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(Qt::green));
    QCOMPARE(Theme::Settings::fromJson(QJsonObject{{"style", "future"}}).style, QStringLiteral("default"));
}

void TestTheme::styleSheet()
{
    Theme::apply(*qApp);
    Theme::Settings settings;
    settings.mode = Theme::Mode::Dark;
    Theme::setSettings(settings, false);
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("border-radius: 8px")));
    QVERIFY(!qApp->styleSheet().contains(QStringLiteral("JetBrains Mono")));
    QVERIFY(!Theme::currentStyle().cornerMarks);

    settings.setStyle(QStringLiteral("hud"));
    Theme::setSettings(settings, false);
    const QString sheet = qApp->styleSheet();
    QVERIFY(!sheet.contains(QStringLiteral("border-radius: 8px")));
    QVERIFY(sheet.contains(QStringLiteral("border-radius: 0px")));
    QVERIFY(sheet.contains(QStringLiteral("JetBrains Mono")));  // hud.qss 叠上了
    // 颜色名字都换成了颜色(注释里的「@名字」不算)
    QVERIFY(!sheet.contains(QRegularExpression(QStringLiteral("@[A-Za-z]"))));
    QVERIFY(Theme::currentStyle().cornerMarks);
    QCOMPARE(Theme::color(QStringLiteral("accent")), QColor(QStringLiteral("#b9a8ff")));
}

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"

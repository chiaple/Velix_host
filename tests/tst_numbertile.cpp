#include <QDoubleSpinBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QSignalSpy>
#include <QTest>

#include "automation/automationstore.h"
#include "data/commandstore.h"
#include "data/channelstore.h"
#include "ui/indicatortile.h"
#include "ui/numbertile.h"

class TestNumberTile : public QObject
{
    Q_OBJECT
private slots:
    void sharesValueAndSendsPreset();
    void indicatorTracksChannel();
};

void TestNumberTile::sharesValueAndSendsPreset()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"variables", QJsonObject{{"TARGET", QJsonObject{{"value", "10"}, {"static", true}}}}}};
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("设置目标值");
    command.content = QStringLiteral("SET,${value}");
    command.lineEnding = "\n";
    const QString id = commands.add(command);
    NumberTile tile(QStringLiteral("目标"), &automation, &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"variable", "TARGET"}, {"commandId", id},
        {"min", 0}, {"max", 100}, {"decimals", 1}}}});
    auto *box = tile.findChild<QDoubleSpinBox *>();
    QVERIFY(box);
    QCOMPARE(box->value(), 10.0);
    QSignalSpy sent(&tile, &Tile::commandRequested);
    box->setValue(12.5);
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("12.5"));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("SET,12.5\n"));
    automation.setSharedValue(QStringLiteral("TARGET"), QStringLiteral("20"));
    QCOMPARE(box->value(), 20.0);
    QCOMPARE(sent.size(), 1); // 流程改变量只更新显示，不向下位机重复发送
}

void TestNumberTile::indicatorTracksChannel()
{
    ChannelStore channels;
    channels.applyMeta({{"温度", "°C"}});
    IndicatorTile tile(QStringLiteral("温度状态"), &channels, nullptr);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channel", "温度"},
        {"warning", 70}, {"danger", 90}}}});
    QLabel *state = nullptr;
    for (QLabel *label : tile.findChildren<QLabel *>())
        if (label->property("role").toString() == QLatin1String("enumText")) state = label;
    QVERIFY(state);
    QCOMPARE(state->text(), QStringLiteral("无数据"));
    channels.appendFrames({{75.0f}});
    QTRY_COMPARE(state->text(), QStringLiteral("● 警告"));
    channels.appendFrames({{95.0f}});
    QTRY_COMPARE(state->text(), QStringLiteral("● 故障"));
}

QTEST_MAIN(TestNumberTile)
#include "tst_numbertile.moc"

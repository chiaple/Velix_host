#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include "automation/automationstore.h"
#include "data/language.h"

class TestLanguage : public QObject
{
    Q_OBJECT

private slots:
    void englishTableTranslatesAnyContext();
    void languagesFromFolders();
    void tableKeepsPlaceholders();
    void exampleFollowsLanguage();
};

void TestLanguage::englishTableTranslatesAnyContext()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("en.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"确定": "OK", "第 %1 帧": "Frame %1", "没翻": ""})");
    file.close();
    // 空的不算，显示中文原文
    QCOMPARE(Language::installTable(*QCoreApplication::instance(), path), 2);
    // 不管上下文(没写 Q_OBJECT 的类运行时上下文是基类)，按原文查
    QCOMPARE(QCoreApplication::translate("WaveformTile", "确定"), QStringLiteral("OK"));
    QCOMPARE(QCoreApplication::translate("QWidget", "第 %1 帧").arg(3), QStringLiteral("Frame 3"));
    QCOMPARE(QCoreApplication::translate("QWidget", "没翻"), QStringLiteral("没翻"));
}

// 中文排第一；用户文件夹里放一个翻译表就多一种语言，名字取 "@name"
void TestLanguage::languagesFromFolders()
{
    QStandardPaths::setTestModeEnabled(true);
    QDir(Language::userFolder()).removeRecursively();
    QVERIFY(QDir().mkpath(Language::userFolder()));
    QFile file(QDir(Language::userFolder()).filePath(QStringLiteral("ja.json")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"@name": "日本語", "确定": "OK"})");
    file.close();
    const QList<Language::Entry> entries = Language::available();
    QCOMPARE(entries.first().code, QStringLiteral("zh"));
    auto ja = std::find_if(entries.begin(), entries.end(), [](const auto &e) { return e.code == QStringLiteral("ja"); });
    QVERIFY(ja != entries.end());
    QCOMPARE(ja->name, QStringLiteral("日本語"));
    Language::setCurrent(QStringLiteral("xx"));  // 翻译表没了：回到中文
    QCOMPARE(Language::current(), QStringLiteral("zh"));
    Language::setCurrent(QStringLiteral("zh"));
    QCOMPARE(Language::install(*QCoreApplication::instance()), 0);
    QDir(Language::userFolder()).removeRecursively();
}

// 仓库里的每个翻译表：%1、%2 … 这些占位符译文里一个都不能少，不然 arg() 填错位置
void TestLanguage::tableKeepsPlaceholders()
{
    const QDir dir(QStringLiteral(VELIX_SOURCE_DIR "/assets/i18n"));
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files);
    QVERIFY(!files.isEmpty());
    for (const QString &name : files) {
    QFile file(dir.filePath(name));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonParseError error;
    const QJsonObject table = QJsonDocument::fromJson(file.readAll(), &error).object();
    QCOMPARE(error.error, QJsonParseError::NoError);
    QVERIFY(!table.isEmpty());
    static const QRegularExpression placeholder(QStringLiteral("%(\\d+|n)"));
    auto placeholders = [](const QString &text) {
        QSet<QString> found;
        for (auto it = placeholder.globalMatch(text); it.hasNext();)
            found.insert(it.next().captured(0));
        return found;
    };
    QStringList wrong;
    for (auto it = table.begin(); it != table.end(); ++it) {
        const QString english = it.value().toString();
        if (it.key() != QStringLiteral("@name") && !english.isEmpty() && placeholders(it.key()) != placeholders(english))
            wrong << it.key() + QStringLiteral(" → ") + english;
    }
    QVERIFY2(wrong.isEmpty(), qPrintable(name + QStringLiteral("：\n") + wrong.join(QLatin1Char('\n'))));
    QVERIFY2(!table.value(QStringLiteral("@name")).toString().isEmpty(), qPrintable(name + QStringLiteral(" 没写 @name")));
    }
}

// 切到英文：测试数据回的是英文，示例流程等的文字也得是英文，不然示例跑不通
void TestLanguage::exampleFollowsLanguage()
{
    QVERIFY(Language::installTable(*QCoreApplication::instance(),
                                   QStringLiteral(VELIX_SOURCE_DIR "/assets/i18n/en.json")) > 0);
    const QJsonObject example = Automation::AutomationStore::example();
    const QJsonArray flows = example.value(QStringLiteral("flows")).toArray();
    const QJsonObject ping = flows.at(0).toObject();
    QCOMPARE(ping.value(QStringLiteral("name")).toString(), QStringLiteral("Handshake test"));
    const QJsonObject wait = ping.value(QStringLiteral("steps")).toArray().at(1).toObject();
    QCOMPARE(wait.value(QStringLiteral("match")).toString(), QStringLiteral("Received command: PING"));
    const QJsonObject versionWait = flows.at(1).toObject().value(QStringLiteral("steps")).toArray().at(3).toObject();
    QCOMPARE(versionWait.value(QStringLiteral("extract")).toObject().value(QStringLiteral("keyword")).toString(),
             QStringLiteral("Received command"));
    const QString pattern = example.value(QStringLiteral("rules")).toArray().at(0).toObject()
                                .value(QStringLiteral("extract")).toObject().value(QStringLiteral("pattern")).toString();
    const QRegularExpressionMatch match = QRegularExpression(pattern).match(QStringLiteral("Test data: running for 7 s"));
    QVERIFY2(match.hasMatch(), qPrintable(pattern));
    QCOMPARE(match.captured(1), QStringLiteral("7"));
}

QTEST_GUILESS_MAIN(TestLanguage)
#include "tst_language.moc"

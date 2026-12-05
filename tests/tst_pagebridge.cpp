// 扩展页面的小工具：相对路径检查、通道区间查询(降采样保留尖峰)
#include <QtTest>

#include <QJsonArray>
#include <QJsonObject>

#include "data/channelstore.h"
#include "data/pagebridge.h"

#include <cmath>
#include <limits>

class TestPageBridge : public QObject
{
    Q_OBJECT

private slots:
    void relativePaths()
    {
        QVERIFY(PageBridge::isValidRelativePath(QStringLiteral("index.html")));
        QVERIFY(PageBridge::isValidRelativePath(QStringLiteral("assets/logo.png")));
        QVERIFY(!PageBridge::isValidRelativePath(QString()));
        QVERIFY(!PageBridge::isValidRelativePath(QStringLiteral("/etc/passwd")));
        QVERIFY(!PageBridge::isValidRelativePath(QStringLiteral("../escape.html")));
        QVERIFY(!PageBridge::isValidRelativePath(QStringLiteral("dir/../escape.html")));
        QVERIFY(!PageBridge::isValidRelativePath(QStringLiteral("win\\path.js")));
        QVERIFY(!PageBridge::isValidRelativePath(QStringLiteral("C:/temp/a.html")));
    }

    void channelRangeExactAndDecimation()
    {
        ChannelStore store(20000);
        store.applyMeta({{QStringLiteral("voltage"), QStringLiteral("V")}});

        QList<QList<float>> frames;
        frames.reserve(10000);
        for (int i = 0; i < 10000; ++i) {
            float v = float(std::sin(double(i) * 0.05) * 10.0);
            if (i == 2345)
                v = 999.5f;
            else if (i == 6789)
                v = -888.25f;
            else if (i == 9995)
                v = std::numeric_limits<float>::quiet_NaN();
            frames.append(QList<float>{v});
        }
        store.appendFrames(frames);

        // 1. 精确区间查询（点数量 <= targetPoints）
        const QJsonObject exact = PageBridge::queryChannelRange(
            &store, QStringLiteral("voltage"), 9990, 10, 50);
        QCOMPARE(exact.value(QStringLiteral("index")).toInt(), 0);
        QCOMPARE(exact.value(QStringLiteral("name")).toString(), QStringLiteral("voltage"));
        QCOMPARE(exact.value(QStringLiteral("unit")).toString(), QStringLiteral("V"));
        QCOMPARE(exact.value(QStringLiteral("decimated")).toBool(), false);
        QCOMPARE(exact.value(QStringLiteral("firstFrame")).toInteger(), qint64(9990));
        QCOMPARE(exact.value(QStringLiteral("lastFrame")).toInteger(), qint64(9999));
        QCOMPARE(exact.value(QStringLiteral("sampleCount")).toInteger(), qint64(10));
        const QJsonArray exactFrames = exact.value(QStringLiteral("frames")).toArray();
        const QJsonArray exactVals = exact.value(QStringLiteral("values")).toArray();
        QCOMPARE(exactFrames.size(), 10);
        QCOMPARE(exactVals.size(), 10);
        QCOMPARE(exactFrames.at(0).toInteger(), qint64(9990));
        QVERIFY(exactVals.at(5).isNull()); // frame 9995 为 NaN -> null

        // 2. 大数据 min-max 降采样保留极端尖峰且不越界
        const QJsonObject decimated = PageBridge::queryChannelRange(
            &store, 0, 0, 10000, 200);
        QCOMPARE(decimated.value(QStringLiteral("decimated")).toBool(), true);
        QCOMPARE(decimated.value(QStringLiteral("sampleCount")).toInteger(), qint64(10000));
        const QJsonArray decFrames = decimated.value(QStringLiteral("frames")).toArray();
        const QJsonArray decVals = decimated.value(QStringLiteral("values")).toArray();
        QVERIFY(!decVals.isEmpty());
        QVERIFY(decVals.size() <= 200);
        QCOMPARE(decFrames.size(), decVals.size());

        bool sawMaxSpike = false;
        bool sawMinSpike = false;
        qint64 prevFrame = -1;
        for (int i = 0; i < decVals.size(); ++i) {
            const qint64 f = decFrames.at(i).toInteger();
            QVERIFY(f >= prevFrame);
            prevFrame = f;
            if (!decVals.at(i).isNull()) {
                const double val = decVals.at(i).toDouble();
                if (std::abs(val - 999.5) < 0.01)
                    sawMaxSpike = true;
                if (std::abs(val - (-888.25)) < 0.01)
                    sawMinSpike = true;
            }
        }
        QVERIFY(sawMaxSpike);
        QVERIFY(sawMinSpike);

        // 3. fromFrame < 0 读取最近 N 帧 & 无效通道兜底
        const QJsonObject latest = PageBridge::queryChannelRange(&store, 0, -1, 50, 100);
        QCOMPARE(latest.value(QStringLiteral("firstFrame")).toInteger(), qint64(9950));
        QCOMPARE(latest.value(QStringLiteral("lastFrame")).toInteger(), qint64(9999));

        const QJsonObject missing = PageBridge::queryChannelRange(&store, QStringLiteral("no_such_ch"), -1, 50, 100);
        QCOMPARE(missing.value(QStringLiteral("index")).toInt(), -1);
        QVERIFY(missing.value(QStringLiteral("values")).toArray().isEmpty());
    }
};

QTEST_MAIN(TestPageBridge)
#include "tst_pagebridge.moc"

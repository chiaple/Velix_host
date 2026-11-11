// 阵列图跟参考比：每格偏差、超出阈值的格数、最大偏差、空值跳过；偏差柱子几格并一根取最大
#include <QTest>

#include <cmath>

#include "analysis/arraygrid.h"

class TestArrayGrid : public QObject
{
    Q_OBJECT
private slots:
    void compare();
    void compareSkipsMissing();
    void bucketMax();
    void detectRowColumn();
    void detectNumbered();
    void detectNothing();
};

void TestArrayGrid::compare()
{
    const ArrayGrid::Comparison c = ArrayGrid::compare({1.0, 2.0, 3.0, 4.0}, {1.0, 2.5, 3.0, 1.0}, 0.4);
    QCOMPARE(c.compared, 4);
    QCOMPARE(c.over, 2);  // 0.5 和 3 超过 0.4
    QCOMPARE(c.maxDiff, 3.0);
    QCOMPARE(c.diffs[1], 0.5);
    QCOMPARE(c.diffs[0], 0.0);
}

void TestArrayGrid::compareSkipsMissing()
{
    // 现在没值、参考没值、参考比现在短：这几格不算
    const ArrayGrid::Comparison c = ArrayGrid::compare({NAN, 2.0, 3.0}, {1.0, NAN}, 0.1);
    QCOMPARE(c.compared, 0);
    QCOMPARE(c.over, 0);
    QVERIFY(std::isnan(c.diffs[0]) && std::isnan(c.diffs[1]) && std::isnan(c.diffs[2]));
}

void TestArrayGrid::bucketMax()
{
    QCOMPARE(ArrayGrid::bucketMax({1, 2, 3}, 5), (QList<double>{1, 2, 3}));  // 放得下：原样
    const QList<double> merged = ArrayGrid::bucketMax({1, 5, 2, NAN, NAN, NAN}, 3);
    QCOMPARE(merged.size(), 3);
    QCOMPARE(merged[0], 5.0);
    QCOMPARE(merged[1], 2.0);
    QVERIFY(std::isnan(merged[2]));
}

static QStringList grid(const QString &prefix, int rows, int columns, const QString &separator = QStringLiteral("-"))
{
    QStringList names;
    for (int r = 1; r <= rows; ++r) {
        for (int c = 1; c <= columns; ++c)
            names << QStringLiteral("%1%2%3%4").arg(prefix).arg(r).arg(separator).arg(c);
    }
    return names;
}

void TestArrayGrid::detectRowColumn()
{
    // 测试数据：16 路别的，后面 T1-1 ~ T6-8
    QStringList names{QStringLiteral("正弦"), QStringLiteral("余弦"), QStringLiteral("状态")};
    names += grid(QStringLiteral("T"), 6, 8);
    names << QStringLiteral("风 X");
    const ArrayGrid::Detected d = ArrayGrid::detect(names);
    QVERIFY(d.found);
    QCOMPARE(d.first, 3);
    QCOMPARE(d.rows, 6);
    QCOMPARE(d.columns, 8);

    // 别的分隔符、从 0 开始的行列
    QStringList zero;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            zero << QStringLiteral("P%1_%2").arg(r).arg(c);
    const ArrayGrid::Detected z = ArrayGrid::detect(zero);
    QVERIFY(z.found);
    QCOMPARE(z.rows, 4);
    QCOMPARE(z.columns, 4);

    // 最后一行不完整：只认完整的几行
    QStringList partial = grid(QStringLiteral("T"), 3, 4);
    partial.removeLast();
    const ArrayGrid::Detected p = ArrayGrid::detect(partial);
    QCOMPARE(p.rows, 2);
    QCOMPARE(p.columns, 4);
}

void TestArrayGrid::detectNumbered()
{
    QStringList names{QStringLiteral("电压")};
    for (int i = 0; i < 64; ++i)
        names << QStringLiteral("Z%1").arg(i);
    const ArrayGrid::Detected d = ArrayGrid::detect(names);
    QVERIFY(d.found);
    QCOMPARE(d.first, 1);
    QCOMPARE(d.rows, 8);
    QCOMPARE(d.columns, 8);

    QStringList cells;
    for (int i = 1; i <= 48; ++i)
        cells << QStringLiteral("电芯%1").arg(i);
    const ArrayGrid::Detected c = ArrayGrid::detect(cells);
    QCOMPARE(c.rows, 6);
    QCOMPARE(c.columns, 8);
}

void TestArrayGrid::detectNothing()
{
    // 没起名的 CH0 ~ CH15、名字各不一样、太少：都不算
    QStringList unnamed;
    for (int i = 0; i < 16; ++i)
        unnamed << QStringLiteral("CH%1").arg(i);
    QVERIFY(!ArrayGrid::detect(unnamed).found);
    QVERIFY(!ArrayGrid::detect({QStringLiteral("正弦"), QStringLiteral("余弦"), QStringLiteral("方波")}).found);
    QVERIFY(!ArrayGrid::detect({QStringLiteral("T1"), QStringLiteral("T2"), QStringLiteral("T3")}).found);
}

QTEST_MAIN(TestArrayGrid)
#include "tst_arraygrid.moc"

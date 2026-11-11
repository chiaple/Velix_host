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

QTEST_MAIN(TestArrayGrid)
#include "tst_arraygrid.moc"

#include <QTest>
#include <QTemporaryDir>
#include <QFile>
#include <QWidget>
#include <QPainter>
#include <QSvgRenderer>
#include <QJsonArray>
#include <QFutureWatcher>
#include <QSignalSpy>
#include "ui/plotexport.h"
#include "ui/latestcomputation.h"
class Painted : public QWidget {
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this); painter.fillRect(rect(), Qt::white);
        painter.fillRect(QRect(10, 10, 60, 40), Qt::blue);
        painter.drawText(90, 40, QStringLiteral("波形 <&>"));
    }
};
class TestPlotExport : public QObject {
    Q_OBJECT
private slots:
    void imageSnapshotsAndFiles();
    void reportsEscapeAndKeepUnits();
    void errorsKeepExistingFiles();
};
void TestPlotExport::imageSnapshotsAndFiles()
{
    QTemporaryDir dir;
    auto *widget = new Painted; widget->resize(360, 180); widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(widget));
    const auto raster = PlotExport::capture(widget, false), vector = PlotExport::capture(widget, true);
    const auto physical = raster.pixels.size();
    delete widget; // 导出仅拥有快照，关闭源控件也能安全完成。
    const auto png = dir.filePath("plot.png"), svg = dir.filePath("plot.svg"), pdf = dir.filePath("report.pdf");
    QFutureWatcher<QString> watcher;
    QSignalSpy finished(&watcher, &QFutureWatcher<QString>::finished);
    watcher.setFuture(QtConcurrent::run(controlComputationPool(), [=] {
        QString error;
        if (!PlotExport::saveImage(raster, png, &error)) return error;
        if (!PlotExport::saveImage(vector, svg, &error)) return error;
        PlotExport::savePdf(QStringLiteral("<h1>测量报告</h1><p>RMS: 1.25 V</p>"), pdf, &error);
        return error;
    }));
    QVERIFY(finished.wait(5000));
    QVERIFY2(watcher.result().isEmpty(), qPrintable(watcher.result()));
    QImage loaded(png); QCOMPARE(loaded.size(), physical);
    QCOMPARE(loaded.pixelColor(int(20 * raster.pixels.devicePixelRatio()), int(20 * raster.pixels.devicePixelRatio())), QColor(Qt::blue));
    QSvgRenderer renderer(svg); QVERIFY(renderer.isValid()); QCOMPARE(renderer.defaultSize(), QSize(360, 180));
    QImage rendered(360, 180, QImage::Format_RGB32); rendered.fill(Qt::white);
    { QPainter painter(&rendered); renderer.render(&painter); }
    QCOMPARE(rendered.pixelColor(20, 20), QColor(Qt::blue));
    QCOMPARE(rendered.pixelColor(100, 100), QColor(Qt::white));
    QFile file(pdf); QVERIFY(file.open(QIODevice::ReadOnly)); QVERIFY(file.readAll().startsWith("%PDF-"));
}
void TestPlotExport::reportsEscapeAndKeepUnits()
{
    QJsonObject report{{"fields", QJsonArray{"rms", "integral"}}, {"labels", QJsonObject{{"rms", "有效值"}, {"integral", "积分"}}},
        {"fromFrame", 1}, {"toFrame", 4}, {"frameIntervalUs", 1000}, {"yMin", -2}, {"yMax", 2},
        {"channels", QJsonArray{QJsonObject{{"index", 0}, {"name", "A,\"<B>"}, {"validSamples", 4},
            {"values", QJsonObject{{"rms", 1.25}, {"integral", QJsonValue()}}},
            {"units", QJsonObject{{"rms", "V"}, {"integral", QStringLiteral("V·s")}}}}}}};
    const auto csv = PlotExport::measurementCsv(report);
    QVERIFY(csv.startsWith("\xEF\xBB\xBF")); QVERIFY(csv.contains("\"A,\"\"<B>\""));
    QVERIFY(csv.contains("1.25,V,,"));
    QVERIFY(!csv.contains("nan"));
    const auto html = PlotExport::measurementHtml(report);
    QVERIFY(html.contains("&lt;B&gt;")); QVERIFY(!html.contains("<B>")); QVERIFY(html.contains(QStringLiteral("V·s")));
}
void TestPlotExport::errorsKeepExistingFiles()
{
    QTemporaryDir dir; const auto path = dir.filePath("existing.txt");
    { QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("keep"); }
    QString error;
    const PlotExport::Image empty;
    QVERIFY(!PlotExport::saveImage(empty, path, &error)); QVERIFY(!error.isEmpty());
    QFile file(path); QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), QByteArray("keep"));
    QVERIFY(!PlotExport::savePdf("test", dir.filePath("missing/report.pdf"), &error));
}
QTEST_MAIN(TestPlotExport)
#include "tst_plotexport.moc"

#include <QTest>
#include <QComboBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include "comm/recording.h"
#include "comm/datasource.h"
#include "ui/connection/replaypanel.h"
#include "ui/theme.h"

class TestRecordingUi : public QObject
{
    Q_OBJECT
private slots:
    void eventsCanBeSelected();
};
void TestRecordingUi::eventsCanBeSelected()
{
    Theme::apply(*qApp);
    QTemporaryDir dir;
    Recorder recorder; QString error;
    const auto path = dir.filePath("events.vxrec");
    QVERIFY(recorder.start(path, &error)); recorder.record("1\n");
    QVERIFY(recorder.addMarker("开始负载测试")); QTest::qWait(10);
    QVERIFY(recorder.addMarker("[WARN] 温度偏高", "warning")); recorder.stop();
    ReplayPanel panel;
    panel.loadSettings({{"path", path}, {"speed", 0.0}});
    QVERIFY(panel.open(&error));
    auto *events = panel.findChild<QComboBox *>("replayEvents");
    QVERIFY(events); QCOMPARE(events->count(), 2);
    QCOMPARE(events->itemText(0).contains(QStringLiteral("开始负载测试")), true);
    events->setCurrentIndex(1);
    QSignalSpy request(&panel, &ReplayPanel::seekRequested);
    QPushButton *jump = nullptr;
    for (auto *button : panel.findChildren<QPushButton *>()) if (button->text() == QStringLiteral("定位事件")) jump = button;
    QVERIFY(jump); QVERIFY(jump->isEnabled()); jump->click();
    QCOMPARE(request.size(), 1); QCOMPARE(request.first().first().toUInt(), events->currentData().toUInt());
    if (!qEnvironmentVariable("VELIX_REPLAY_PREVIEW").isEmpty()) {
        panel.resize(850, 130); panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QVERIFY(panel.grab().save(qEnvironmentVariable("VELIX_REPLAY_PREVIEW")));
    }
    panel.source()->close();
    panel.loadSettings({{"path", "another.vxrec"}});
    QCOMPARE(events->count(), 0); QVERIFY(!jump->isEnabled());
}
QTEST_MAIN(TestRecordingUi)
#include "tst_recordingui.moc"

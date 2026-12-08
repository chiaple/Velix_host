#include <QTest>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>

#include "data/filestore.h"
#include "ui/filepanel.h"

class TestFilePanel : public QObject
{
    Q_OBJECT
private slots:
    void longFolderNameFitsSidebar();
    void importsLocalFolder();
};

// 文件夹名很长(在线电影文件夹)时，标题截成「…」，不能把列表撑得比侧边栏还宽、整个列表挤到一边
void TestFilePanel::longFolderNameFitsSidebar()
{
    FileStore store;
    const QString parent = store.addFolder(QStringLiteral("电影"));
    const QString child = store.addFolder(
        QStringLiteral("007之国产凌凌漆[国粤多音轨+简繁英字幕].From.Beijing.With.Love.1994.BluRay.1080p.x264"), parent);
    QVERIFY(!child.isEmpty());
    FileEntry entry;
    entry.id = QStringLiteral("f1");
    entry.name = QStringLiteral("From.Beijing.With.Love.1994.BluRay.1080p.x264.DTS-HD.MA.5.1.mkv");
    entry.path = QStringLiteral("/nonexistent/a.mkv");
    entry.folder = child;
    store.add(entry);

    FilePanel panel(&store);
    panel.resize(300, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *scroll = panel.findChild<QScrollArea *>();
    QVERIFY(scroll);
    // 每个文件夹标题都点一遍(折叠 / 展开)，列表都不能比可视区宽
    for (int round = 0; round < 2; ++round) {
        const auto headers = scroll->widget()->findChildren<QPushButton *>();
        for (QPushButton *header : headers) {
            if (header->property("role").toString() != QLatin1String("folderHeader") || !header->isVisible())
                continue;
            QTest::mouseClick(header, Qt::LeftButton);
            QCoreApplication::processEvents();
            QVERIFY2(scroll->widget()->width() <= scroll->viewport()->width(),
                     qPrintable(QStringLiteral("%1 > %2").arg(scroll->widget()->width()).arg(scroll->viewport()->width())));
            QCOMPARE(scroll->horizontalScrollBar()->value(), 0);
            for (QPushButton *shown : scroll->widget()->findChildren<QPushButton *>()) {
                if (shown->property("role").toString() == QLatin1String("folderHeader") && shown->isVisible())
                    QVERIFY(shown->fontMetrics().horizontalAdvance(shown->text()) <= shown->width());
                if (shown->property("role").toString() == QLatin1String("folderHeader") && shown->text().contains(QStringLiteral("…")))
                    QVERIFY(shown->text().endsWith(QLatin1Char('1')));  // 截中间，末尾的文件数留着
            }
            break;  // 点完一个就重建了，重新找
        }
    }
}

// 添加电脑上的文件夹：建同名文件夹、子文件夹照搬，隐藏的跳过；再导入一次不重复
void TestFilePanel::importsLocalFolder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = dir.filePath(QStringLiteral("固件"));
    QVERIFY(QDir().mkpath(base + QStringLiteral("/boot")));
    QVERIFY(QDir().mkpath(base + QStringLiteral("/.git")));
    for (const QString &name : {QStringLiteral("/app.bin"), QStringLiteral("/boot/loader.hex"), QStringLiteral("/.git/config")}) {
        QFile file(base + name);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }

    FileStore store;
    FilePanel panel(&store);
    QCOMPARE(panel.importDirectory(base), 2);
    QVERIFY(store.folders().contains(QStringLiteral("固件")));
    QVERIFY(store.folders().contains(QStringLiteral("固件/boot")));
    QStringList placed;
    for (int i = 0; i < store.count(); ++i)
        placed << store.at(i).folder + QLatin1Char(':') + store.at(i).name;
    placed.sort();
    QCOMPARE(placed, (QStringList{QStringLiteral("固件/boot:loader"), QStringLiteral("固件:app")}));
    // 再导入一次：文件夹并进去，文件不重复
    QCOMPARE(panel.importDirectory(base), 0);
    QCOMPARE(store.count(), 2);
}

QTEST_MAIN(TestFilePanel)
#include "tst_filepanel.moc"

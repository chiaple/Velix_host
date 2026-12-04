// 悬停亮边：控件里放进原生内容(网页控件的 WKWebView)时，覆盖层被 Qt 变成原生视图会接走点击，
// 亮边模块自己发现并去掉覆盖层，改画在控件本身上——不用各个控件自己处理
#include <QPointer>
#include <QRegion>
#include <QTest>
#include <QWidget>

#include "ui/revealhover.h"

class TestRevealHover : public QObject
{
    Q_OBJECT
private slots:
    void overlayStaysForPlainContent();
    void nativeContentDropsOverlay();
    void contentRepaintSkipsOverlay();
};

namespace {
class PaintCounter : public QObject
{
public:
    int paints = 0;

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Paint)
            ++paints;
        return false;
    }
};
} // namespace

// 覆盖层只占边上一圈：里面的内容(示波器每帧)重画时不连带重画覆盖层
void TestRevealHover::contentRepaintSkipsOverlay()
{
    QWidget host;
    host.resize(300, 200);
    auto *content = new QWidget(&host);
    content->setGeometry(host.rect().adjusted(4, 4, -4, -4));
    RevealHover::attachOverlay(&host);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QWidget *overlay = host.findChild<QWidget *>(QStringLiteral("revealOverlay"));
    QVERIFY(overlay);
    QCOMPARE(overlay->geometry(), host.rect());
    QVERIFY(!overlay->mask().contains(QPoint(150, 100)));
    QVERIFY(overlay->mask().contains(QPoint(1, 1)));

    PaintCounter counter;
    overlay->installEventFilter(&counter);
    for (int i = 0; i < 5; ++i) {
        content->repaint();
        QCoreApplication::processEvents();
    }
    QCOMPARE(counter.paints, 0);
    host.resize(400, 260);  // 改变大小后遮罩跟着变
    QCoreApplication::processEvents();
    QVERIFY(overlay->mask().contains(QPoint(398, 258)));
    QVERIFY(!overlay->mask().contains(QPoint(200, 130)));
}

void TestRevealHover::overlayStaysForPlainContent()
{
    QWidget host;
    host.resize(200, 120);
    RevealHover::attachOverlay(&host);
    new QWidget(&host);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QCoreApplication::processEvents();
    QWidget *overlay = host.findChild<QWidget *>(QStringLiteral("revealOverlay"));
    QVERIFY(overlay);
    QVERIFY(!overlay->internalWinId());
}

void TestRevealHover::nativeContentDropsOverlay()
{
    QWidget host;
    host.resize(200, 120);
    RevealHover::attachOverlay(&host);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QPointer<QWidget> overlay = host.findChild<QWidget *>(QStringLiteral("revealOverlay"));
    QVERIFY(overlay);

    auto *native = new QWidget(&host);  // 相当于网页视图：要了系统窗口句柄，同级的覆盖层也跟着变成原生的
    native->winId();
    QTRY_VERIFY(!overlay);
    QVERIFY(!host.findChild<QWidget *>(QStringLiteral("revealOverlay")));
    host.update();  // 亮边改画在控件本身：重画不出错
    QCoreApplication::processEvents();
}

QTEST_MAIN(TestRevealHover)
#include "tst_revealhover.moc"

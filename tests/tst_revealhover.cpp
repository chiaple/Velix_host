// 悬停亮边：控件里放进原生内容(网页控件的 WKWebView)时，覆盖层被 Qt 变成原生视图会接走点击，
// 亮边模块自己发现并去掉覆盖层，改画在控件本身上——不用各个控件自己处理
#include <QPointer>
#include <QTest>
#include <QWidget>

#include "ui/revealhover.h"

class TestRevealHover : public QObject
{
    Q_OBJECT
private slots:
    void overlayStaysForPlainContent();
    void nativeContentDropsOverlay();
};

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

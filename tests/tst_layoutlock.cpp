#include <cmath>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>
#include <QUndoStack>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QJsonObject>
#include <QLineEdit>
#include <QTabBar>
#include <QStackedWidget>
#include <QScrollArea>
#include "ui/undoshortcuts.h"
#include "ui/pageclosecommand.h"

#include "ui/buttontile.h"
#include "ui/tilecanvas.h"

class TestLayoutLock : public QObject
{
    Q_OBJECT
private slots:
    void remotePreviewIsTransient();
    void doubleClickOnlyOpensCatalogOnBlankCanvas();
    void lockedButtonStillSends();
    void closeUndoKeepsStateAndLifetime();
    void resizeCanBeUndone();
    void fitAspectRatioKeepsWidthOrNarrows();  // 内容要求长宽比(视频)：调高度；下面挡住了改宽度；可撤销
    void fitAspectRatioBeforeShown();
    void chromeDisplayModes();                 // 名称、✕、缩放把手：每种控件有默认值，用户改了存进布局，鼠标进出淡入淡出          // 窗口还没显示时视频第一帧就到了，也要算对
    void pageCloseRestoresInstanceAndHistory();
    void pageCloseOrderAndLifetime();
    void pageCloseKeyboardUndo();
    void moveAndArrangeTilesUndoAtomically();
    void dragOutFloatsAndDragBackDocks();     // 拖出窗口变成独立窗口，拖回页面上放回；在独立窗口里关掉可撤销
};

void TestLayoutLock::remotePreviewIsTransient()
{
    TileCanvas canvas;
    canvas.resize(960, 400);
    auto *tile = new ButtonTile("preview");
    const QRect original(0, 0, 80, 30);
    canvas.addTile(tile, original);
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    const QRect initial = tile->geometry();
    const QJsonObject preview{{"tile", 0}, {"type", tile->typeName()}, {"x", 100}, {"y", 15}, {"w", 90}, {"h", 32}};
    canvas.previewRemote(preview);
    QCOMPARE(tile->geometry(), initial);
    QTRY_VERIFY(tile->x() > initial.x() + 300);
    QCOMPARE(tile->gridRect(), original);
    QVERIFY(canvas.dragPreview().isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(tile->geometry(), initial, 1500);
    canvas.previewRemote(preview);
    QTest::qWait(40);
    const auto intermediate = tile->geometry();
    const QRect finalCells(120, 20, 80, 30);
    canvas.syncPosition(tile, finalCells);
    QCOMPARE(tile->geometry(), intermediate);
    QCOMPARE(tile->gridRect(), finalCells);
    QTRY_COMPARE(tile->x(), initial.x() + 480);
    QCOMPARE(canvas.undoStack()->count(), 0);
}

void TestLayoutLock::doubleClickOnlyOpensCatalogOnBlankCanvas()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *empty = new QWidget;
    auto *layout = new QHBoxLayout(empty);
    auto *quickAdd = new QPushButton(QStringLiteral("添加终端"), empty);
    layout->addWidget(quickAdd);
    canvas.setEmptyWidget(empty);
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));

    QSignalSpy opened(&canvas, &TileCanvas::blankDoubleClicked);
    const QPoint blank(650, 280);
    QTest::mouseDClick(&canvas, Qt::LeftButton, Qt::NoModifier, blank);
    QCOMPARE(opened.size(), 1);
    QCOMPARE(opened.takeFirst().first().toPoint(), blank);

    const QPoint buttonPos = quickAdd->mapTo(&canvas, quickAdd->rect().center());
    QTest::mouseDClick(&canvas, Qt::LeftButton, Qt::NoModifier, buttonPos);
    QTest::mouseDClick(&canvas, Qt::RightButton, Qt::NoModifier, blank);
    QVERIFY(opened.isEmpty());

    auto *tile = new ButtonTile(QStringLiteral("test"));
    canvas.addTile(tile, QRect(0, 0, 90, 40));
    const QPoint tilePos = tile->geometry().center();
    QTest::mouseDClick(&canvas, Qt::LeftButton, Qt::NoModifier, tilePos);
    QVERIFY(opened.isEmpty());

    canvas.setLayoutLocked(true);
    QTest::mouseDClick(&canvas, Qt::LeftButton, Qt::NoModifier, blank);
    QVERIFY(opened.isEmpty());
}

void TestLayoutLock::lockedButtonStillSends()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *tile = new ButtonTile("test");
    tile->loadJson(QJsonObject{{"settings", QJsonObject{{"command", "PING"}, {"lineEnding", "\n"}}}});
    canvas.addTile(tile, QRect(0, 0, 100, 40));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    auto *button = tile->findChild<QPushButton *>("commandButton");
    QVERIFY(button);
    QSignalSpy sent(tile, &Tile::commandRequested);
    QSignalSpy dragged(tile, &Tile::handleDragStarted);
    canvas.setLayoutLocked(true);
    const QRect original = tile->gridRect();
    QVERIFY(tile->isLayoutLocked());
    QTest::mouseClick(button, Qt::LeftButton);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("PING\n"));

    const QPoint start = button->rect().center();
    QTest::mousePress(button, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(button, start + QPoint(50, 20), 30);
    QTest::mouseRelease(button, Qt::LeftButton, Qt::NoModifier, start + QPoint(50, 20));
    QCOMPARE(dragged.size(), 0);
    QCOMPARE(tile->gridRect(), original);
    QVERIFY(!tile->resizeGrip()->isVisible());
    auto *close = tile->findChild<QToolButton *>("closeButton");
    QVERIFY(close);
    QVERIFY(!close->isVisible());
    QSignalSpy closed(tile, &Tile::closeRequested);
    close->click();
    QCOMPARE(closed.size(), 0);

    canvas.setLayoutLocked(false);
    const int sentBeforeDrag = sent.size();
    QTest::mousePress(button, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(button, start + QPoint(80, 40), 30);
    QTest::mouseRelease(button, Qt::LeftButton, Qt::NoModifier, start + QPoint(80, 40));
    QCOMPARE(dragged.size(), 1);
    QCOMPARE(sent.size(), sentBeforeDrag); // 解锁后拖动不会误发命令
    QVERIFY(tile->gridRect() != original);
    const QRect moved = tile->gridRect();
    canvas.undoStack()->undo();
    QCOMPARE(tile->gridRect(), original);
    canvas.undoStack()->redo();
    QCOMPARE(tile->gridRect(), moved);

    canvas.setLayoutLocked(true);
    auto *later = new ButtonTile("new");
    canvas.addTile(later);
    QVERIFY(later->isLayoutLocked());
}

void TestLayoutLock::closeUndoKeepsStateAndLifetime()
{
    TileCanvas canvas;
    canvas.undoStack()->setUndoLimit(2);
    auto *tile = new ButtonTile("saved");
    tile->loadJson(QJsonObject{{"title", "saved"}, {"settings", QJsonObject{{"command", "PING"}}}});
    const auto settings = tile->toJson().value("settings");
    QPointer<Tile> retained(tile);
    canvas.addTile(tile, QRect(0, 0, 80, 30), true);
    canvas.addTile(new ButtonTile("other"), QRect(90, 0, 80, 30), true);
    canvas.closeTile(tile); // 淘汰最早的添加命令，但关闭命令仍需要保留同一个控件
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(retained);
    QVERIFY(!canvas.tiles().contains(tile));
    canvas.undoStack()->undo();
    QVERIFY(canvas.tiles().contains(tile));
    QCOMPARE(tile->title(), QString("saved"));
    QCOMPARE(tile->toJson().value("settings"), settings);
    canvas.undoStack()->redo();
    QVERIFY(!canvas.tiles().contains(tile));
    canvas.undoStack()->clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(retained.isNull());
}

void TestLayoutLock::resizeCanBeUndone()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *tile = new ButtonTile("resize");
    canvas.addTile(tile, QRect(0, 0, 80, 30));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    QTest::mouseMove(tile, tile->rect().bottomRight() - QPoint(10, 10));
    QWidget *grip = tile->resizeGrip();
    const QRect before = tile->gridRect();
    const QPoint origin = grip->rect().center();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, origin);
    QTest::mouseMove(grip, origin + QPoint(60, 35), 30);
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, origin + QPoint(60, 35));
    const QRect after = tile->gridRect();
    QVERIFY(before != after);
    canvas.undoStack()->undo();
    QCOMPARE(tile->gridRect(), before);
    canvas.undoStack()->redo();
    QCOMPARE(tile->gridRect(), after);
}

void TestLayoutLock::chromeDisplayModes()
{
    auto nameLabel = [](Tile *tile) {
        for (QLabel *label : tile->findChildren<QLabel *>())
            if (label->property("role").toString() == QLatin1String("tileTitle"))
                return label;
        return static_cast<QLabel *>(nullptr);
    };
    ButtonTile tile("按钮 1");
    tile.resize(200, 120);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *close = tile.findChild<QToolButton *>(QStringLiteral("closeButton"));
    QLabel *name = nameLabel(&tile);
    QVERIFY(close && name);

    // 按钮默认不显示名称；✕ 鼠标移上来才出现。旧布局(没有 chrome)也是这样
    QCOMPARE(tile.titleMode(), Tile::ChromeMode::Never);
    QVERIFY(!name->isVisible());
    QVERIFY(!close->isVisible());
    QVERIFY(!tile.toJson().contains("chrome"));

    // 鼠标进来：✕ 马上出现并淡入；出去：淡出完才藏起来
    QEnterEvent enter(QPointF(10, 10), QPointF(10, 10), QPointF(10, 10));
    QApplication::sendEvent(&tile, &enter);
    QVERIFY(close->isVisible());
    QTRY_COMPARE(tile.chromeOpacity(), 1.0);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&tile, &leave);
    QVERIFY(close->isVisible());  // 还在淡出
    QTRY_VERIFY(!close->isVisible());
    QCOMPARE(tile.chromeOpacity(), 0.0);

    // 用户改成名称常驻、按钮常驻：存进布局，读回来一样
    tile.setTitleMode(Tile::ChromeMode::Always);
    tile.setControlsMode(Tile::ChromeMode::Always);
    QVERIFY(name->isVisible());
    QVERIFY(close->isVisible());
    const QJsonObject json = tile.toJson();
    QCOMPARE(json.value("chrome").toObject().value("title").toString(), QStringLiteral("always"));
    QCOMPARE(json.value("chrome").toObject().value("controls").toString(), QStringLiteral("always"));
    ButtonTile restored("按钮 2");
    restored.loadJson(json);
    QCOMPARE(restored.titleMode(), Tile::ChromeMode::Always);
    QCOMPARE(restored.controlsMode(), Tile::ChromeMode::Always);

    // ✕ 和缩放把手不能设成不显示
    tile.setControlsMode(Tile::ChromeMode::Never);
    QCOMPARE(tile.controlsMode(), Tile::ChromeMode::Hover);

    // 布局锁定：✕ 不显示
    tile.setControlsMode(Tile::ChromeMode::Always);
    tile.setLayoutLocked(true);
    QVERIFY(!close->isVisible());
}

void TestLayoutLock::fitAspectRatioBeforeShown()
{
    TileCanvas canvas;
    canvas.resize(960, 600);
    auto *tile = new ButtonTile("video");
    canvas.addTile(tile, QRect(0, 0, 96, 60));
    // 没显示过：布局还没排，放内容的那块也要按控件大小算
    QVERIFY(tile->contentAreaSize().width() > 0 && tile->contentAreaSize().height() > 0);
    emit tile->aspectRatioRequested(16.0 / 9.0);
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    QTRY_VERIFY(tile->gridRect().height() < 60);
    // 滑到新大小有动画，等它停下
    QTRY_VERIFY(qAbs(double(tile->contentAreaSize().width()) / tile->contentAreaSize().height() - 16.0 / 9.0) < 0.15);
}

void TestLayoutLock::fitAspectRatioKeepsWidthOrNarrows()
{
    TileCanvas canvas;
    canvas.resize(960, 600);
    auto *tile = new ButtonTile("video");
    canvas.addTile(tile, QRect(0, 0, 96, 30));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    auto contentRatio = [tile] {
        const QSize c = tile->contentAreaSize();
        return double(c.width()) / c.height();
    };

    const QRect before = tile->gridRect();
    emit tile->aspectRatioRequested(16.0 / 9.0);
    QCOMPARE(tile->gridRect().width(), before.width());  // 宽度不变，只调高度
    QVERIFY(tile->gridRect().height() > before.height());
    QTRY_VERIFY2(std::abs(contentRatio() - 16.0 / 9.0) < 0.06, qPrintable(QString::number(contentRatio())));  // 滑过去的
    canvas.undoStack()->undo();
    QCOMPARE(tile->gridRect(), before);
    QTest::qWait(400);

    // 下面放着别的控件：保持高度、改窄
    auto *below = new ButtonTile("below");
    canvas.addTile(below, QRect(0, 30, 96, 20));
    emit tile->aspectRatioRequested(16.0 / 9.0);
    QCOMPARE(tile->gridRect().height(), before.height());
    QVERIFY(tile->gridRect().width() < before.width());
    QTRY_VERIFY2(std::abs(contentRatio() - 16.0 / 9.0) < 0.06, qPrintable(QString::number(contentRatio())));

    // 布局锁定时不调整
    const QRect locked = tile->gridRect();
    canvas.setLayoutLocked(true);
    emit tile->aspectRatioRequested(1.0);
    QCOMPARE(tile->gridRect(), locked);
    canvas.setLayoutLocked(false);

    // 锁定比例：拖右下角缩放，高度跟着宽度走
    below->deleteLater();
    canvas.removeTile(below);
    QTest::qWait(400);
    tile->setAspectLock(16.0 / 9.0);
    QTest::mouseMove(tile, tile->rect().bottomRight() - QPoint(10, 10));
    QWidget *grip = tile->resizeGrip();
    const QPoint origin = grip->rect().center();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, origin);
    QTest::mouseMove(grip, origin + QPoint(160, 0), 30);  // 只往右拉
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, origin + QPoint(160, 0));
    QVERIFY(tile->gridRect().height() > locked.height());  // 高度也跟着变大
    QTRY_VERIFY2(std::abs(contentRatio() - 16.0 / 9.0) < 0.08, qPrintable(QString::number(contentRatio())));
}

void TestLayoutLock::pageCloseRestoresInstanceAndHistory()
{
    QTabBar tabs;
    QStackedWidget pages;
    QUndoStack history;
    QObject::connect(&tabs, &QTabBar::currentChanged, &pages, &QStackedWidget::setCurrentIndex);
    auto add = [&](const QString &name) {
        auto *scroll = new QScrollArea;
        auto *canvas = new TileCanvas(nullptr, &history);
        scroll->setWidget(canvas);
        pages.addWidget(scroll); tabs.addTab(name);
        QObject::connect(canvas, &TileCanvas::historyActivated, &tabs, [&, scroll] { tabs.setCurrentIndex(pages.indexOf(scroll)); });
        return canvas;
    };
    auto *first = add(QStringLiteral("第一页面"));
    auto *second = add(QStringLiteral("第二页面"));
    auto *tile = new ButtonTile(QStringLiteral("保留配置"));
    tile->loadJson({{"settings", QJsonObject{{"command", "ON"}, {"trigger", "both"}, {"releaseCommand", "OFF"}}}});
    const QRect geometry(30, 20, 80, 30);
    first->addTile(tile, geometry, true);
    first->setScreen(true);
    const QJsonObject saved = tile->toJson();
    QPointer<TileCanvas> retained(first);
    QPointer<Tile> button(tile);
    auto *page = pages.widget(0);
    history.push(new PageCloseCommand(&tabs, &pages, 0));
    QCOMPARE(tabs.count(), 1); QCOMPARE(pages.count(), 1);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(retained && button);
    history.undo();
    QCOMPARE(pages.widget(0), page);
    QCOMPARE(tabs.tabText(0), QStringLiteral("第一页面"));
    QCOMPARE(tabs.currentIndex(), 0);
    QCOMPARE(tile->toJson(), saved);
    QVERIFY(first->isScreen());
    history.undo(); // 接着撤销原来的添加控件操作。
    QVERIFY(first->tiles().isEmpty());
    history.redo();
    QCOMPARE(first->tiles().size(), 1);
    QCOMPARE(tile->gridRect(), geometry);
    history.redo();
    QCOMPARE(pages.count(), 1);
    history.undo();
    second->addTile(new ButtonTile(QStringLiteral("新编辑")), QRect(0, 0, 80, 30), true);
    QCOMPARE(tabs.currentIndex(), 1);
    history.undo();
    QCOMPARE(tabs.currentIndex(), 1);
    QVERIFY(second->tiles().isEmpty());
    history.undo(); // 跨页面撤销时要切回实际被修改的页面。
    QCOMPARE(tabs.currentIndex(), 0);
    QVERIFY(first->tiles().isEmpty());
    QVERIFY(!history.canUndo());
}

void TestLayoutLock::pageCloseOrderAndLifetime()
{
    QTabBar tabs;
    QStackedWidget pages;
    QUndoStack history;
    history.setUndoLimit(2);
    QObject::connect(&tabs, &QTabBar::currentChanged, &pages, &QStackedWidget::setCurrentIndex);
    for (const QString &name : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}) {
        pages.addWidget(new QWidget); tabs.addTab(name);
    }
    tabs.setCurrentIndex(2);
    QPointer<QWidget> a = pages.widget(0), b = pages.widget(1), c = pages.widget(2);
    history.push(new PageCloseCommand(&tabs, &pages, 1));
    QCOMPARE(pages.currentWidget(), c.data()); // 关闭非当前页不能切错页面。
    history.push(new PageCloseCommand(&tabs, &pages, 0));
    QCOMPARE(tabs.count(), 1);
    history.undo(); history.undo();
    QCOMPARE(pages.widget(0), a.data()); QCOMPARE(pages.widget(1), b.data()); QCOMPARE(pages.widget(2), c.data());
    QCOMPARE(tabs.tabText(0), QStringLiteral("A")); QCOMPARE(tabs.tabText(1), QStringLiteral("B"));
    history.redo(); history.redo();
    history.clear();
    QVERIFY(a.isNull() && b.isNull());
    QVERIFY(c); // 清历史只释放关闭的页，当前页保留。
    pages.addWidget(new QWidget); tabs.addTab(QStringLiteral("D"));
    QPointer<QWidget> restored = pages.widget(0);
    history.push(new PageCloseCommand(&tabs, &pages, 0));
    history.undo();
    history.clear();
    QVERIFY(restored); // 清理撤销后的命令不能删除已恢复的页面。
}

void TestLayoutLock::pageCloseKeyboardUndo()
{
    QWidget window;
    auto *workspace = new QWidget(&window);
    auto *sideButton = new QPushButton(QStringLiteral("侧边栏"), &window);
    auto *editor = new QLineEdit(&window);
    auto *tabs = new QTabBar(workspace);
    tabs->setFocusPolicy(Qt::StrongFocus);
    tabs->setAutoHide(true);
    auto *pages = new QStackedWidget(workspace);
    pages->setFocusPolicy(Qt::StrongFocus);
    auto *left = new QVBoxLayout(workspace); left->addWidget(tabs); left->addWidget(pages);
    auto *right = new QVBoxLayout; right->addWidget(sideButton); right->addWidget(editor);
    auto *layout = new QHBoxLayout(&window); layout->addWidget(workspace); layout->addLayout(right);
    QUndoStack history;
    QObject::connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
    pages->addWidget(new QPushButton(QStringLiteral("页面 A"))); tabs->addTab(QStringLiteral("A"));
    auto *closing = new QPushButton(QStringLiteral("页面 B"));
    pages->addWidget(closing); tabs->addTab(QStringLiteral("B")); tabs->setCurrentIndex(1);
    auto *undo = history.createUndoAction(workspace);
    auto *redo = history.createRedoAction(workspace);
    undo->setShortcuts(QKeySequence::keyBindings(QKeySequence::Undo));
    redo->setShortcuts(redoShortcuts());
    for (auto *action : {undo, redo}) { action->setShortcutContext(Qt::WindowShortcut); workspace->addAction(action); }
    window.resize(700, 400); window.show(); window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    closing->setFocus();
    QVERIFY(closing->hasFocus());
    history.push(new PageCloseCommand(tabs, pages, 1));
    QCOMPARE(pages->count(), 1);
    QVERIFY(pages->hasFocus()); // 只剩一页时标签栏自动隐藏，焦点必须交给仍然可见的画布区域。
    QTest::keySequence(QApplication::focusWidget(), QKeySequence(QKeySequence::Undo));
    QCOMPARE(pages->count(), 2);
    QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("B"));
    QTest::keySequence(QApplication::focusWidget(), QKeySequence(QKeySequence::Redo));
    QCOMPARE(pages->count(), 1);
    // Ctrl+Y、Ctrl+Shift+Z 两种重做写法都认(macOS 默认只有 ⌘⇧Z，用户按 ⌘Y 没反应过)
    for (const QKeySequence &redoKey : {QKeySequence(Qt::CTRL | Qt::Key_Y), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)}) {
        QTest::keySequence(QApplication::focusWidget(), QKeySequence(QKeySequence::Undo));
        QCOMPARE(pages->count(), 2);
        QTest::keySequence(QApplication::focusWidget(), redoKey);
        QCOMPARE(pages->count(), 1);
    }
    sideButton->setFocus();
    QTest::keySequence(sideButton, QKeySequence(QKeySequence::Undo));
    QCOMPARE(pages->count(), 2); // 焦点移到工作台外也能撤销。
    editor->setFocus(); QTest::keyClicks(editor, "abc");
    QVERIFY(editor->isUndoAvailable());
    QTest::keySequence(editor, QKeySequence(QKeySequence::Undo));
    QCOMPARE(editor->text(), QString());
    QCOMPARE(pages->count(), 2); // 文本输入框保留自己的撤销。
    QDialog dialog(&window); auto *dialogButton = new QPushButton(QStringLiteral("设置"), &dialog);
    auto *dialogLayout = new QVBoxLayout(&dialog); dialogLayout->addWidget(dialogButton);
    dialog.setModal(true); dialog.show(); dialog.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&dialog));
    dialogButton->setFocus();
    QTest::keySequence(dialogButton, QKeySequence(QKeySequence::Redo));
    QCOMPARE(pages->count(), 2); // 其他窗口不能误触发主窗口的撤销/重做。
}

void TestLayoutLock::moveAndArrangeTilesUndoAtomically()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *a = new ButtonTile(QStringLiteral("A"));
    auto *b = new ButtonTile(QStringLiteral("B"));
    const QRect initA(0, 0, 80, 30);
    const QRect initB(80, 0, 80, 30);
    canvas.addTile(a, initA, true);
    canvas.addTile(b, initB, true);

    QVERIFY(canvas.moveTile(a, QRect(160, 0, 80, 30), true));
    QCOMPARE(a->gridRect(), QRect(160, 0, 80, 30));
    canvas.undoStack()->undo();
    QCOMPARE(a->gridRect(), initA);

    // 批量排列：如果故意传重叠矩形，应自动避让而不重叠，且一次撤销全部还原
    const QList<QPair<Tile *, QRect>> overlapping = {
        {a, QRect(0, 0, 120, 40)},
        {b, QRect(0, 0, 120, 40)},
    };
    QVERIFY(canvas.arrangeTiles(overlapping, true));
    QVERIFY(!a->gridRect().intersects(b->gridRect()));
    canvas.undoStack()->undo();
    QCOMPARE(a->gridRect(), initA);
    QCOMPARE(b->gridRect(), initB);
}

void TestLayoutLock::dragOutFloatsAndDragBackDocks()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    canvas.move(100, 100);
    auto *tile = new ButtonTile("drag");
    auto *other = new ButtonTile("other");
    canvas.addTile(tile, QRect(0, 0, 60, 30));
    canvas.addTile(other, QRect(100, 0, 60, 30));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    const QRect cells = tile->gridRect();

    // 按住左边的边拖到窗口外面松手
    const QPoint edge(2, tile->height() / 2);
    QVERIFY(tile->isInHeader(edge));
    QTest::mousePress(tile, Qt::LeftButton, Qt::NoModifier, edge);
    QTest::mouseMove(tile, edge + QPoint(30, 0));
    const QPoint outside = tile->mapFromGlobal(canvas.frameGeometry().bottomRight() + QPoint(80, 80));
    QTest::mouseMove(tile, outside);
    QVERIFY(tile->isHidden());  // 拖出去时换成跟着鼠标的截图
    QTest::mouseRelease(tile, Qt::LeftButton, Qt::NoModifier, outside);
    QTRY_VERIFY(canvas.isFloating(tile));
    QVERIFY(tile->isFloating());
    QVERIFY(tile->window() != &canvas);
    QVERIFY(tile->isVisible());
    QVERIFY(canvas.tiles().contains(tile));  // 仍属于这一页
    QCOMPARE(tile->gridRect(), cells);
    QVERIFY(canvas.floatingGeometry(tile).isValid());

    // 原处留着占位：别的控件挪不进去
    QVERIFY(canvas.moveTile(other, QRect(0, 0, 60, 30), false));
    QVERIFY(!other->gridRect().intersects(cells));

    // 按住名称把窗口拖回页面上：显示落点，松手放回(落在占位那里)
    QPointer<QWidget> floating = tile->window();
    QTest::mousePress(tile, Qt::LeftButton, Qt::NoModifier, edge);
    const QPoint overPage = tile->mapFromGlobal(canvas.mapToGlobal(QPoint(20, 20)));
    QTest::mouseMove(tile, overPage);
    // 窗口跟着鼠标挪了，松手的位置按挪过之后的窗口重新换算
    const QPoint released = tile->mapFromGlobal(canvas.mapToGlobal(QPoint(20, 20)));
    QTest::mouseRelease(tile, Qt::LeftButton, Qt::NoModifier, released);
    QTRY_VERIFY(!canvas.isFloating(tile));
    QCOMPARE(tile->parentWidget(), &canvas);
    QVERIFY(tile->gridRect().intersects(cells));
    QVERIFY(!tile->gridRect().intersects(other->gridRect()));
    QTRY_VERIFY(floating.isNull());  // 窗口删掉了

    // 双击占位放回原处
    canvas.floatTile(tile);
    QVERIFY(canvas.isFloating(tile));
    // 改名后独立窗口的标题跟着变(任务栏、调度中心里显示的)
    tile->setTitle(QStringLiteral("改名后"));
    QCOMPARE(tile->window()->windowTitle(), QStringLiteral("改名后"));
    const QRect placeholder = tile->gridRect();
    QTest::mouseDClick(&canvas, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QTRY_VERIFY(!canvas.isFloating(tile));
    QCOMPARE(tile->gridRect(), placeholder);

    // 锁定长宽比的内容(视频)：独立窗口拖右下角改大小时高度跟着宽度走，内容要求比例时调窗口高度
    canvas.floatTile(tile);
    QVERIFY(canvas.isFloating(tile));
    tile->setAspectLock(2.0);
    QWidget *grip = tile->resizeGrip();
    const QPoint gripPos = grip->rect().center();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, gripPos);
    QTest::mouseMove(grip, gripPos + QPoint(200, 10));
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, gripPos + QPoint(200, 10));
    const auto contentRatio = [tile] {
        const QSize content = tile->contentAreaSize();
        return double(content.width()) / content.height();
    };
    QTRY_VERIFY2(qAbs(contentRatio() - 2.0) < 0.05, qPrintable(QString::number(contentRatio())));
    // 只往下拖：宽度跟着高度变大，比例不变
    const QSize before = tile->window()->size();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, gripPos);
    QTest::mouseMove(grip, gripPos + QPoint(0, 80));
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, gripPos + QPoint(0, 80));
    QTRY_VERIFY(tile->window()->height() > before.height() + 40);
    QVERIFY(tile->window()->width() > before.width() + 100);
    QVERIFY2(qAbs(contentRatio() - 2.0) < 0.05, qPrintable(QString::number(contentRatio())));
    // 系统缩放(macOS 上拖无边框窗口的边缘)：不经过把手，窗口自己校正回内容比例
    const QSize sized = tile->window()->size();
    tile->window()->resize(sized.width(), sized.height() + 150);
    QTRY_VERIFY2(qAbs(contentRatio() - 2.0) < 0.05, qPrintable(QString::number(contentRatio())));
    QVERIFY(tile->window()->width() > sized.width() + 200);
    tile->window()->resize(sized.width() - 100, tile->window()->height());
    QTRY_VERIFY2(qAbs(contentRatio() - 2.0) < 0.05, qPrintable(QString::number(contentRatio())));
    // 窗口不超出屏幕的可用区域(超出系统会截短，比例就不对了)
    emit tile->aspectRatioRequested(0.2);
    tile->setAspectLock(0.2);
    QTRY_VERIFY(tile->window()->height() <= tile->screen()->availableGeometry().height());
    tile->setAspectLock(0);
    emit tile->aspectRatioRequested(1.0);
    QTRY_VERIFY2(qAbs(contentRatio() - 1.0) < 0.05, qPrintable(QString::number(contentRatio())));
    canvas.dockTile(tile);

    // 在独立窗口里关掉，撤销后放回格子
    canvas.floatTile(tile);
    QVERIFY(canvas.isFloating(tile));
    canvas.closeTile(tile);
    QVERIFY(!canvas.tiles().contains(tile));
    QVERIFY(!tile->isFloating());
    canvas.undoStack()->undo();
    QVERIFY(canvas.tiles().contains(tile));
    QCOMPARE(tile->parentWidget(), &canvas);
    QVERIFY(!canvas.isFloating(tile));
}

QTEST_MAIN(TestLayoutLock)
#include "tst_layoutlock.moc"

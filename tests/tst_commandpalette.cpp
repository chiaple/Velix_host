#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QSignalSpy>
#include <QTest>

#include "data/commandregistry.h"
#include "ui/commandpalette.h"

// 命令面板(#9 第 2 阶段)：输入即搜、↑↓ 选、回车执行、Esc / 点外面收起、焦点还回去
class TestCommandPalette : public QObject
{
    Q_OBJECT

private slots:
    void searchAndExecute();
    void keyboardNavigation();
    void closesAndRestoresFocus();
};

namespace {
CommandRegistry::Command make(const QString &id, const QString &title, std::function<void()> run,
                              const QString &keyText = {})
{
    CommandRegistry::Command command;
    command.id = id;
    command.title = title;
    command.run = std::move(run);
    command.keyText = keyText;
    return command;
}
} // namespace

void TestCommandPalette::searchAndExecute()
{
    QMainWindow window;
    window.resize(900, 600);
    CommandRegistry registry;
    QString ran;
    registry.add(make("connect", "连接 / 断开", [&ran] { ran = "connect"; }, "Ctrl+Shift+K"));
    registry.add(make("exportCsv", "导出 CSV", [&ran] { ran = "exportCsv"; }));
    registry.add(make("settings", "打开设置", [&ran] { ran = "settings"; }));
    CommandPalette palette(&registry, &window);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    palette.popUp();
    QVERIFY(palette.isVisible());
    QCOMPARE(palette.list()->count(), 3);
    // 居中、不超出窗口
    QVERIFY(palette.geometry().left() >= 0 && palette.geometry().right() <= window.width());
    QVERIFY(qAbs(palette.geometry().center().x() - window.width() / 2) <= 1);

    QTest::keyClicks(palette.input(), "csv");
    QCOMPARE(palette.list()->count(), 1);
    QTest::keyClick(palette.input(), Qt::Key_Return);
    QVERIFY(!palette.isVisible());
    QTRY_COMPARE(ran, QStringLiteral("exportCsv"));  // 收起后才执行

    // 再打开：输入框清空，刚用过的排第一
    palette.popUp();
    QVERIFY(palette.input()->text().isEmpty());
    QCOMPARE(palette.list()->item(0)->text(), QStringLiteral("导出 CSV"));

    // 没有匹配的：列表藏起来
    palette.input()->setText(QStringLiteral("不存在的命令"));  // keyClicks 只能打 ASCII
    QCOMPARE(palette.list()->count(), 0);
    QVERIFY(!palette.list()->isVisible());
    QVERIFY(!palette.activateCurrent());
}

void TestCommandPalette::keyboardNavigation()
{
    QMainWindow window;
    window.resize(900, 600);
    CommandRegistry registry;
    QString ran;
    for (const char *id : {"a", "b", "c"})
        registry.add(make(id, QString::fromLatin1(id), [&ran, id] { ran = QString::fromLatin1(id); }));
    CommandPalette palette(&registry, &window);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    palette.popUp();
    QCOMPARE(palette.list()->currentRow(), 0);
    QTest::keyClick(palette.input(), Qt::Key_Down);
    QTest::keyClick(palette.input(), Qt::Key_Down);
    QCOMPARE(palette.list()->currentRow(), 2);
    QTest::keyClick(palette.input(), Qt::Key_Down);  // 到头绕回第一条
    QCOMPARE(palette.list()->currentRow(), 0);
    QTest::keyClick(palette.input(), Qt::Key_Up);
    QCOMPARE(palette.list()->currentRow(), 2);
    QTest::keyClick(palette.input(), Qt::Key_PageUp);
    QCOMPARE(palette.list()->currentRow(), 0);
    QTest::keyClick(palette.input(), Qt::Key_Down);
    QTest::keyClick(palette.input(), Qt::Key_Enter);
    QTRY_COMPARE(ran, QStringLiteral("b"));

    // 单击一行直接执行
    palette.popUp();
    QListWidget *list = palette.list();
    const int row = list->row(list->findItems("c", Qt::MatchExactly).first());
    QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(row)).center());
    QTRY_COMPARE(ran, QStringLiteral("c"));
    QVERIFY(!palette.isVisible());
}

void TestCommandPalette::closesAndRestoresFocus()
{
    QMainWindow window;
    window.resize(900, 600);
    auto *editor = new QLineEdit(&window);
    window.setCentralWidget(editor);
    CommandRegistry registry;
    registry.add(make("a", "a", [] {}));
    CommandPalette palette(&registry, &window);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();
    editor->setFocus();
    QTRY_VERIFY(editor->hasFocus());

    QSignalSpy hidden(&palette, &CommandPalette::hidden);
    palette.popUp();
    QTRY_VERIFY(palette.input()->hasFocus());
    QTest::keyClick(palette.input(), Qt::Key_Escape);
    QVERIFY(!palette.isVisible());
    QCOMPARE(hidden.size(), 1);
    QTRY_VERIFY(editor->hasFocus());  // 焦点还给原来的输入框

    // 点面板外面：收起
    palette.popUp();
    QTest::mouseClick(editor, Qt::LeftButton, {}, QPoint(10, editor->height() - 10));
    QVERIFY(!palette.isVisible());
}

QTEST_MAIN(TestCommandPalette)
#include "tst_commandpalette.moc"

// 指令列表的拖动排序：用真的鼠标按下 / 移动 / 松开拖把手 ⠿。
// 松手时只换顺序的话，行不重建、只挪位置；拖空了一个组时整个重建、删掉正在被拖的那一行，这里专门检查这一步不崩(最好开 AddressSanitizer 跑)。
// 要在 xcb 平台下跑(xvfb-run)，offscreen 下鼠标事件也能用，但真拖一次更接近实际
#include <QLabel>

#include <algorithm>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QSignalSpy>
#include <QTest>

#include "data/commandloop.h"
#include "data/commandstore.h"
#include "ui/commandpanel.h"
#include "ui/modbuscommandeditor.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QTimer>

class TestCommandPanel : public QObject
{
    Q_OBJECT
private slots:
    void dragReordersWithinGroup();
    void dragIntoOtherGroup();
    void loopButtonFollowsState();
    void narrowPanelKeepsButtonsVisible();
    void modbusCommandParts();
    void rebaseKeepsRows();
    void modbusFormatInDialog();
};

static QString addCommand(CommandStore &store, const QString &name, const QString &group = {})
{
    Command command;
    command.name = name;
    command.content = name;
    command.group = group;
    command.intervalMs = 100000;  // 测试里不想让它真的一直发
    return store.add(command);
}

static QStringList names(const CommandStore &store)
{
    QStringList result;
    for (int i = 0; i < store.count(); ++i)
        result.append(store.at(i).name + QLatin1Char('/') + store.at(i).group);
    return result;
}

// 找到某条指令那一行的拖动把手和那一行
static QLabel *handleOf(CommandPanel &panel, const QString &id)
{
    for (QLabel *label : panel.findChildren<QLabel *>()) {
        if (label->property("commandId").toString() == id && label->isVisible())
            return label;
    }
    return nullptr;
}

// 列表里从上到下显示的是哪几条(按行的位置排)
static QStringList shownOrder(CommandPanel &panel)
{
    QList<QPair<int, QString>> rows;
    for (QLabel *label : panel.findChildren<QLabel *>()) {
        const QString id = label->property("commandId").toString();
        if (!id.isEmpty() && label->isVisible())
            rows.append({label->parentWidget()->mapTo(&panel, QPoint()).y(), id});
    }
    std::sort(rows.begin(), rows.end());
    QStringList ids;
    for (const auto &row : rows) ids.append(row.second);
    return ids;
}

// 按住 from 的把手，拖到 target 控件的 targetPos(target 自己的坐标)松开
static void drag(QWidget *handle, QWidget *target, const QPoint &targetPos)
{
    const QPoint start = handle->rect().center();
    const QPoint end = handle->mapFromGlobal(target->mapToGlobal(targetPos));
    QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, start);
    // 分几步挪过去，跟真的拖一样一路经过中间的行
    for (int step = 1; step <= 5; ++step)
        QTest::mouseMove(handle, start + (end - start) * step / 5, 10);
    QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, end);
    QTest::qWait(50);  // 让 deleteLater 真的执行，被拖的那一行在这时删掉
}

void TestCommandPanel::dragReordersWithinGroup()
{
    CommandStore store;
    const QString a = addCommand(store, "a");
    addCommand(store, "b");
    const QString c = addCommand(store, "c");
    CommandPanel panel(&store);
    panel.resize(360, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    // c 拖到 a 的上半截：放在 a 前面
    QLabel *handleC = handleOf(panel, c);
    QWidget *rowA = handleOf(panel, a)->parentWidget();
    QVERIFY(handleC && rowA);
    QWidget *rowC = handleC->parentWidget();
    drag(handleC, rowA, QPoint(rowA->width() / 2, 4));
    QCOMPARE(names(store), (QStringList{"c/", "a/", "b/"}));
    // 只换了顺序：还是原来那一行控件(没重建)，显示的顺序跟着变
    QCOMPARE(handleOf(panel, c)->parentWidget(), rowC);
    QCOMPARE(shownOrder(panel), (QStringList{c, a, store.at(2).id}));

    // 再把 c 拖到最下面
    handleC = handleOf(panel, c);
    QWidget *rowB = handleOf(panel, store.at(2).id)->parentWidget();
    drag(handleC, rowB, QPoint(rowB->width() / 2, rowB->height() + 20));
    QCOMPARE(names(store), (QStringList{"a/", "b/", "c/"}));
}

void TestCommandPanel::dragIntoOtherGroup()
{
    CommandStore store;
    const QString a = addCommand(store, "a", "电机");
    const QString b = addCommand(store, "b", "电机");
    const QString c = addCommand(store, "c", "电源");
    CommandPanel panel(&store);
    panel.resize(360, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    // a 拖到 c 的上半截：进「电源」组，排在 c 前面
    QWidget *rowC = handleOf(panel, c)->parentWidget();
    drag(handleOf(panel, a), rowC, QPoint(rowC->width() / 2, 4));
    QCOMPARE(names(store), (QStringList{"b/电机", "a/电源", "c/电源"}));

    // c 拖到 b 的下半截(电机组最后，紧挨着「电源」标题上面)：进「电机」组最后
    QWidget *rowB = handleOf(panel, b)->parentWidget();
    drag(handleOf(panel, c), rowB, QPoint(rowB->width() / 2, rowB->height() - 4));
    QCOMPARE(names(store), (QStringList{"b/电机", "c/电机", "a/电源"}));
    QCOMPARE(shownOrder(panel), (QStringList{b, c, a}));

    // 把「电源」组最后一条拖走：组空了，标题要去掉，整个重建
    rowB = handleOf(panel, b)->parentWidget();
    drag(handleOf(panel, a), rowB, QPoint(rowB->width() / 2, 4));
    QCOMPARE(names(store), (QStringList{"a/电机", "b/电机", "c/电机"}));
    QCOMPARE(shownOrder(panel), (QStringList{a, b, c}));
    for (QWidget *widget : panel.findChildren<QWidget *>())
        QVERIFY(!(widget->property("role").toString() == "commandGroup" && widget->isVisible()
                  && widget->property("group").toString() == "电源"));
}

void TestCommandPanel::loopButtonFollowsState()
{
    CommandStore store;
    const QString a = addCommand(store, "a");
    CommandPanel panel(&store);
    QSignalSpy sent(&panel, &CommandPanel::loopSendRequested);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QPushButton *loopButton = nullptr;
    for (QPushButton *button : panel.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("循环"))
            loopButton = button;
    }
    QVERIFY(loopButton);
    loopButton->click();
    QVERIFY(panel.loop()->isRunning(a));
    QVERIFY(loopButton->isChecked());
    QCOMPARE(sent.size(), 1);  // 开始时马上发一次
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("a\r\n"));

    panel.stopAllLoops();  // 断开连接时主窗口这样调
    QVERIFY(!loopButton->isChecked());
}

// 侧边栏窄、指令名长：名字截成「…」，右边的 循环 / 发送 / ⚙ / ✕ 都还在看得见的地方，不被裁掉
void TestCommandPanel::narrowPanelKeepsButtonsVisible()
{
    CommandStore store;
    addCommand(store, QStringLiteral("SENSORLESS_VERY_LONG_COMMAND_NAME"), QStringLiteral("HS"));
    CommandPanel panel(&store);
    panel.resize(300, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QTest::qWait(20);
    QWidget *viewport = panel.findChild<QScrollArea *>()->viewport();
    const QRect visible = viewport->rect();
    for (QToolButton *button : panel.findChildren<QToolButton *>()) {
        if (!button->isVisible() || button->objectName() != QStringLiteral("closeButton"))
            continue;
        const QRect inViewport(button->mapTo(viewport, QPoint(0, 0)), button->size());
        QVERIFY2(visible.contains(inViewport),
                 qPrintable(QStringLiteral("关闭按钮在 %1,%2 宽 %3，视口宽 %4").arg(inViewport.x()).arg(inViewport.y())
                                .arg(inViewport.width()).arg(visible.width())));
    }
    QLabel *name = nullptr;
    for (QLabel *label : panel.findChildren<QLabel *>()) {
        if (label->property("role").toString() == QStringLiteral("commandName") && label->isVisible())
            name = label;
    }
    QVERIFY(name);
    QVERIFY(name->text().endsWith(QChar(0x2026)));
    QCOMPARE(name->toolTip(), QStringLiteral("SENSORLESS_VERY_LONG_COMMAND_NAME"));
}

// Modbus 表单：命令拆成表单的几项、再拼回去；手写的复杂命令拆不了
void TestCommandPanel::rebaseKeepsRows()
{
    CommandStore store;
    Command cmd;
    cmd.format = Command::Format::Modbus;
    cmd.content = "W 6403 1";
    const auto id = store.add(cmd);
    cmd.content = "R 6402 1";
    store.add(cmd);
    const auto other = addCommand(store, "unchanged");
    CommandPanel panel(&store);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *handle = handleOf(panel, id);
    auto *otherHandle = handleOf(panel, other);
    QVERIFY(handle && otherHandle);
    QSignalSpy changed(&store, &CommandStore::changed);
    panel.rebaseModbusCommands(0, 1);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(store.at(0).content, QString("W 6404 1"));
    QCOMPARE(store.at(1).content, QString("R 6403 1"));
    QCOMPARE(handleOf(panel, id), handle);
    QCOMPARE(handleOf(panel, other), otherHandle);
    for (auto *label : handle->parentWidget()->findChildren<QLabel *>()) {
        if (label->property("role") == "commandContent") {
            QCOMPARE(label->toolTip(), store.at(0).content);
            panel.rebaseModbusCommands(1, 0);
            QCOMPARE(label->toolTip(), QString("W 6403 1"));
            return;
        }
    }
    QFAIL("Missing command content");
}

void TestCommandPanel::modbusCommandParts()
{
    ModbusCommandEditor::Parts parts;
    QVERIFY(ModbusCommandEditor::split(QStringLiteral("W16 @3 速度 ${value} float32 cdab"), &parts));
    QCOMPARE(parts.op, QStringLiteral("W16"));
    QCOMPARE(parts.slave, 3);
    QCOMPARE(parts.target, QStringLiteral("速度"));
    QCOMPARE(parts.value, QStringLiteral("${value}"));
    QCOMPARE(parts.type, QStringLiteral("float32"));
    QCOMPARE(parts.order, QStringLiteral("cdab"));
    QCOMPARE(ModbusCommandEditor::join(parts), QStringLiteral("W16 @3 速度 ${value} float32 cdab"));

    QVERIFY(ModbusCommandEditor::split(QStringLiteral("r 30001 4 hex"), &parts));
    QCOMPARE(parts.op, QStringLiteral("R03"));
    QCOMPARE(parts.count, 4);
    QCOMPARE(ModbusCommandEditor::join(parts), QStringLiteral("R03 30001 4 hex"));

    QVERIFY(!ModbusCommandEditor::split(QStringLiteral("RAW 03 00 00 00 01"), &parts));
    QVERIFY(!ModbusCommandEditor::split(QStringLiteral("W 40001"), &parts));  // 写没有值
    QVERIFY(!ModbusCommandEditor::split(QStringLiteral("W 40001 5 abc"), &parts));
}

// 指令对话框选「Modbus」：表单拼出命令写进内容，存下来是 Modbus 格式；测点从主窗口给的列表里选
void TestCommandPanel::modbusFormatInDialog()
{
    CommandStore store;
    Command command;
    command.name = QStringLiteral("转速");
    command.content = QStringLiteral("SPEED ${value}");
    const QString id = store.add(command);
    CommandPanel panel(&store);
    Modbus::Point point;
    point.name = QStringLiteral("转速设定");
    point.address = 100;
    panel.setModbusPoints([point] { return QList<Modbus::Point>{point}; });
    panel.resize(400, 300);
    panel.show();

    QToolButton *editButton = nullptr;
    for (QToolButton *button : panel.findChildren<QToolButton *>()) {
        if (button->toolTip() == QStringLiteral("修改"))
            editButton = button;
    }
    QVERIFY(editButton);
    bool checked = false;
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto *format = dialog->findChild<QComboBox *>(QStringLiteral("commandFormat"));
        auto *content = dialog->findChild<QLineEdit *>(QStringLiteral("commandContent"));
        auto *editor = dialog->findChild<ModbusCommandEditor *>();
        QVERIFY(format && content && editor);
        QVERIFY(!editor->isVisible());
        format->setCurrentIndex(format->findData(int(Command::Format::Modbus)));
        QVERIFY(editor->isVisible());
        QCOMPARE(content->text(), QStringLiteral("W 40001 ${value}"));  // 原内容读不回表单：按表单重拼
        auto *target = editor->findChild<QComboBox *>(QStringLiteral("modbusTarget"));
        QCOMPARE(target->count(), 1);
        target->setCurrentIndex(0);
        auto *op = editor->findChild<QComboBox *>(QStringLiteral("modbusOp"));
        op->setCurrentIndex(op->findData(QStringLiteral("W06")));
        QCOMPARE(content->text(), QStringLiteral("W06 转速设定 ${value}"));
        // 手改内容也读回表单
        content->setText(QString());
        QTest::keyClicks(content, QStringLiteral("R04 30005 2"));
        QCOMPARE(op->currentData().toString(), QStringLiteral("R04"));
        QCOMPARE(editor->findChild<QSpinBox *>(QStringLiteral("modbusCount"))->value(), 2);
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons->button(QDialogButtonBox::Ok)->isEnabled());
        checked = true;
        buttons->button(QDialogButtonBox::Ok)->click();
    });
    editButton->click();
    QVERIFY(checked);
    const Command &saved = store.at(store.indexOf(id));
    QCOMPARE(saved.format, Command::Format::Modbus);
    QCOMPARE(saved.content, QStringLiteral("R04 30005 2"));
}

QTEST_MAIN(TestCommandPanel)
#include "tst_commandpanel.moc"

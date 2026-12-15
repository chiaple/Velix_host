#include <QAbstractItemView>
#include <QCompleter>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStringListModel>
#include <QTemporaryFile>
#include <QTest>

#include <limits>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "data/filestore.h"
#include "data/commandstore.h"
#include "data/channelstore.h"
#include "ui/indicatortile.h"
#include "ui/numbertile.h"
#include "ui/variablecompleter.h"
#include "ui/flowstatustile.h"
#include "ui/helptext.h"

// 名称标签上显示的字
static QString shownTitle(const QWidget &tile)
{
    for (QLabel *label : tile.findChildren<QLabel *>())
        if (label->property("role").toString() == QLatin1String("tileTitle")) return label->text();
    return QString();
}

class TestNumberTile : public QObject
{
    Q_OBJECT
private slots:
    void sharesValueAndSendsPreset();
    void receivesNumericFeedback();
    void indicatorTracksChannel();
    void loadingDoesNotOverwriteVariable();
    void helpTextToggle();
    void textModeSharesString();
    void completesFileTagsAndChoices();
    void flowStatusFollowsRunner();
    void flowStatusShowsFileProblems();
    void showsOwningProfile();
};

void TestNumberTile::receivesNumericFeedback()
{
    Automation::AutomationStore automation;
    QStringList errors;
    QVERIFY(automation.load({{"variables", QJsonObject{{"TARGET", QJsonObject{{"value", "0"}, {"static", true}}}}}},
                            nullptr, &errors));
    CommandStore commands;
    Command preset;
    preset.content = "SET_CUR ${value}";
    const auto id = commands.add(preset);
    NumberTile tile("目标", &automation, &commands);
    tile.loadJson({{"settings", QJsonObject{{"variable", "TARGET"}, {"commandId", id}, {"feedbackChannel", "电流限制"}}}});
    QCOMPARE(tile.feedbackChannel(), QString("电流限制"));
    QCOMPARE(tile.toJson().value("settings").toObject().value("feedbackChannel").toString(), tile.feedbackChannel());
    auto *edit = tile.findChild<QLineEdit *>();
    QSignalSpy sent(&tile, &Tile::commandRequested);
    tile.syncCommand("SET_CUR -2.50\r\n");
    QCOMPARE(edit->text(), QString("-2.50"));
    QCOMPARE(automation.variables().value("TARGET"), QString("-2.50"));
    tile.syncCommand("SET_CUR abc");
    QCOMPARE(edit->text(), QString("-2.50"));
    tile.syncValue("1.25");
    QCOMPARE(edit->text(), QString("1.25"));
    emit edit->editingFinished();
    QCOMPARE(sent.count(), 0);
}

void TestNumberTile::sharesValueAndSendsPreset()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"variables", QJsonObject{{"TARGET", QJsonObject{{"value", "10"}, {"static", true}}}}}};
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("设置目标值");
    command.content = QStringLiteral("SET,${value}");
    command.lineEnding = "\n";
    const QString id = commands.add(command);
    NumberTile tile(QStringLiteral("目标"), &automation, &commands);
    // 老布局里数字模式的 min / max / decimals 读到也不管
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"variable", "TARGET"}, {"commandId", id},
        {"min", 0}, {"max", 100}, {"decimals", 1}}}});
    auto *edit = tile.findChild<QLineEdit *>();
    QVERIFY(edit);
    QCOMPARE(edit->text(), QStringLiteral("10"));
    QSignalSpy sent(&tile, &Tile::commandRequested);
    edit->setText(QStringLiteral("12.5"));
    emit edit->editingFinished();
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("12.5"));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("SET,12.5\n"));
    automation.setSharedValue(QStringLiteral("TARGET"), QStringLiteral("20"));
    QCOMPARE(edit->text(), QStringLiteral("20"));
    QCOMPARE(sent.size(), 1); // 流程改变量只更新显示，不向下位机重复发送

    // ↑ / ↓ 按最后一位微调，马上生效
    edit->setText(QStringLiteral("0.5"));
    QTest::keyClick(edit, Qt::Key_Up);
    QCOMPARE(edit->text(), QStringLiteral("0.6"));
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("0.6"));
    QTest::keyClick(edit, Qt::Key_Down);
    QTest::keyClick(edit, Qt::Key_Down);
    QCOMPARE(edit->text(), QStringLiteral("0.4"));

    // 十六进制指令：${value:u16be} 按类型编成字节；不是数字就不发
    command.format = Command::Format::Hex;
    command.content = QStringLiteral("01 06 00 10 ${value:u16be*10}");
    commands.update(0, command);
    const qsizetype before = sent.size();
    edit->setText(QStringLiteral("30.5"));
    emit edit->editingFinished();
    QCOMPARE(sent.size(), before + 1);
    QCOMPARE(sent.last().first().toByteArray().toHex(' '), QByteArray("01 06 00 10 01 31"));  // 305
    edit->setText(QStringLiteral("abc"));
    emit edit->editingFinished();
    QCOMPARE(sent.size(), before + 1);
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("abc"));
}

void TestNumberTile::indicatorTracksChannel()
{
    ChannelStore channels;
    channels.applyMeta({{"温度", "°C"}});
    IndicatorTile tile(QStringLiteral("温度状态"), &channels, nullptr);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channel", "温度"},
        {"warning", 70}, {"danger", 90}}}});
    tile.show();
    QLabel *state = nullptr;
    for (QLabel *label : tile.findChildren<QLabel *>())
        if (label->property("role").toString() == QLatin1String("enumText")) state = label;
    QVERIFY(state);
    QCOMPARE(state->text(), QStringLiteral("无数据"));
    channels.appendFrames({{75.0f}});
    QTRY_COMPARE(state->text(), QStringLiteral("● 警告"));
    channels.appendFrames({{95.0f}});
    QTRY_COMPARE(state->text(), QStringLiteral("● 故障"));
    // 后面来的是无效值：还显示最近一个有效值的状态；清空数据后重新从头找
    channels.appendFrames({{std::numeric_limits<float>::quiet_NaN()}});
    QTest::qWait(250);
    QCOMPARE(state->text(), QStringLiteral("● 故障"));
    channels.clear();
    QTRY_COMPARE(state->text(), QStringLiteral("无数据"));
    channels.appendFrames({{20.0f}});
    QTRY_COMPARE(state->text(), QStringLiteral("● 正常"));
}

// 读布局时改范围 / 小数位数，数值框会把值夹进范围并发 valueChanged：不能因此改掉变量、给设备发命令。
// 控件改共享变量也不发 changed(那会让侧边栏「自动化」整个重建，拖滑条时每一下都重建)
void TestNumberTile::loadingDoesNotOverwriteVariable()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"variables", QJsonObject{{"TARGET", QJsonObject{{"value", "50"}, {"static", true}}}}}};
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("设置目标值");
    command.content = QStringLiteral("SET,${value}");
    const QString id = commands.add(command);
    NumberTile tile(QStringLiteral("目标"), &automation, &commands);
    QSignalSpy sent(&tile, &Tile::commandRequested);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"variable", "TARGET"}, {"commandId", id},
        {"min", 60}, {"max", 100}, {"decimals", 3}}}});
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("50"));
    QCOMPARE(sent.size(), 0);

    QSignalSpy changed(&automation, &Automation::AutomationStore::changed);
    QSignalSpy kept(&automation, &Automation::AutomationStore::keptValueChanged);
    auto *edit = tile.findChild<QLineEdit *>();
    edit->setText(QStringLiteral("70"));
    emit edit->editingFinished();
    QCOMPARE(automation.variables().value(QStringLiteral("TARGET")), QStringLiteral("70"));
    QCOMPARE(kept.size(), 1);
    QCOMPARE(changed.size(), 0);
}

// 静态说明文字默认关闭，绑定 HelpText::attach 后在窗体和表单中整行隐藏
void TestNumberTile::helpTextToggle()
{
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));  // 不碰真正的设置
    QSettings().remove(QStringLiteral("ui/showHelp"));
    QVERIFY(!HelpText::shown());

    QWidget window;
    auto *form = new QFormLayout(&window);
    auto *label = new QLabel(QStringLiteral("说明"), &window);
    form->addRow(QStringLiteral("名字"), new QLabel(QStringLiteral("值"), &window));
    form->addRow(label);
    HelpText::attach(label);
    window.show();
    QCoreApplication::processEvents();
    QVERIFY(!label->isVisible());
    QVERIFY(!form->isRowVisible(label));

    QWidget other;
    auto *note = new QLabel(QStringLiteral("说明"), &other);
    HelpText::attach(note);
    other.show();
    QCoreApplication::processEvents();
    QVERIFY(!note->isVisible());
    QSettings().remove(QStringLiteral("ui/showHelp"));
}

// 文字模式：固件标签这类不是数字的值，回车后写进共享变量；文本指令照样填 ${value}
void TestNumberTile::textModeSharesString()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"variables", QJsonObject{{"FLASH_TARGET", "7583"}}}};
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    automation.share(QStringLiteral("FLASH_TARGET"));
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("选择固件");
    command.content = QStringLiteral("FW,${value}");
    command.lineEnding = "\n";
    const QString id = commands.add(command);
    NumberTile tile(QStringLiteral("固件"), &automation, &commands);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"variable", "FLASH_TARGET"}, {"commandId", id}}}});
    auto *edit = tile.findChild<QLineEdit *>();
    QVERIFY(edit);
    QCOMPARE(edit->text(), QStringLiteral("7583"));
    QSignalSpy sent(&tile, &Tile::commandRequested);
    edit->setText(QStringLiteral(" b76a "));
    emit edit->editingFinished();
    QCOMPARE(automation.variables().value(QStringLiteral("FLASH_TARGET")), QStringLiteral("b76a"));
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("FW,b76a\n"));
    emit edit->editingFinished();  // 没改：不重复发送
    QCOMPARE(sent.size(), 1);
    automation.setSharedValue(QStringLiteral("FLASH_TARGET"), QStringLiteral("de14"));  // 流程改了：框里跟着变
    QCOMPARE(edit->text(), QStringLiteral("de14"));
    // 名称标签：默认名显示变量名，用户改过名就显示用户起的
    NumberTile named(QStringLiteral("输入框 3"), &automation, &commands);
    named.loadJson(QJsonObject{{"title", "输入框 3"}, {"settings", QJsonObject{{"variable", "FLASH_TARGET"}}}});
    QCOMPARE(shownTitle(named), QStringLiteral("FLASH_TARGET"));
    named.setTitle(QStringLiteral("主程序"));
    QCOMPARE(shownTitle(named), QStringLiteral("主程序"));
}

// 输入框控件跟侧边栏一样，联想变量可选值与文件区的标签 / 文件名，选中联想项立即生效
void TestNumberTile::completesFileTagsAndChoices()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{
        {"variables", QJsonObject{
            {"EEPROM_TARGET", QJsonObject{
                {"value", "AUTO"},
                {"static", true},
                {"choices", QJsonArray{"AUTO", "SAFE"}},
            }},
        }},
    };
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));

    FileStore files;
    FileEntry eeprom;
    eeprom.name = QStringLiteral("28A_eeprom.bin");
    eeprom.tags = {QStringLiteral("039c")};
    files.add(eeprom);

    CommandStore commands;
    NumberTile tile(QStringLiteral("输入框 1"), &automation, &commands);
    tile.setFileStore(&files);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"variable", "EEPROM_TARGET"}}}});

    auto *edit = tile.findChild<QLineEdit *>();
    QVERIFY(edit);
    QCompleter *completer = edit->completer();
    QVERIFY(completer);
    QCOMPARE(completer->caseSensitivity(), Qt::CaseInsensitive);
    QCOMPARE(completer->filterMode(), Qt::MatchContains);

    QAbstractItemModel *model = completer->model();
    QVERIFY(model);
    auto findEntry = [&](const QString &value, const QString &kind) -> QModelIndex {
        for (int r = 0; r < model->rowCount(); ++r) {
            const QModelIndex idx = model->index(r, 0);
            if (idx.data(Qt::DisplayRole).toString() == value
                && idx.data(VariableCompleter::KindRole).toString() == kind)
                return idx;
        }
        return {};
    };
    QVERIFY(findEntry(QStringLiteral("AUTO"), QStringLiteral("choice")).isValid());
    QVERIFY(findEntry(QStringLiteral("SAFE"), QStringLiteral("choice")).isValid());

    const QModelIndex tagIdx = findEntry(QStringLiteral("039c"), QStringLiteral("tag"));
    QVERIFY(tagIdx.isValid());
    QCOMPARE(tagIdx.data(Qt::EditRole).toString(), QStringLiteral("039c"));  // 填入的仍是纯值
    QCOMPARE(tagIdx.data(VariableCompleter::DetailRole).toString(), QStringLiteral("28A_eeprom.bin"));
    QVERIFY(tagIdx.data(Qt::ToolTipRole).toString().contains(QStringLiteral("标签：039c")));
    QVERIFY(tagIdx.data(Qt::ToolTipRole).toString().contains(QStringLiteral("28A_eeprom.bin")));

    const QModelIndex fileIdx = findEntry(QStringLiteral("28A_eeprom.bin"), QStringLiteral("file"));
    QVERIFY(fileIdx.isValid());
    QCOMPARE(fileIdx.data(VariableCompleter::DetailRole).toString(), QStringLiteral("039c"));

    // 选中联想项立即更新共享变量
    emit completer->activated(QStringLiteral("039c"));
    QCOMPARE(automation.variables().value(QStringLiteral("EEPROM_TARGET")), QStringLiteral("039c"));

    // 文件区新增很长名字的文件后，候选列表自动刷新，且下拉框加宽以完整显示并带悬停全文提示
    FileEntry flash;
    flash.name = QStringLiteral("28A测试用风机有感FOC_EEPROM_v2.3.1_CRC_7583.bin");
    flash.tags = {QStringLiteral("7583")};
    files.add(flash);
    edit->resize(100, 24);
    completer = edit->completer();
    QVERIFY(completer);
    model = completer->model();
    QVERIFY(model);
    QVERIFY(findEntry(QStringLiteral("7583"), QStringLiteral("tag")).isValid());
    QVERIFY(findEntry(flash.name, QStringLiteral("file")).isValid());
    completer->setCompletionPrefix(QStringLiteral("28A测试"));
    QVERIFY(completer->popup());
    QVERIFY(completer->popup()->minimumWidth() > edit->width());
    const QString tip = completer->completionModel()->index(0, 0).data(Qt::ToolTipRole).toString();
    QVERIFY(tip.contains(flash.name));
    QVERIFY(tip.contains(QStringLiteral("7583")));
}

void TestNumberTile::flowStatusFollowsRunner()
{
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{{"flows", QJsonArray{
        QJsonObject{{"id", "Boot"}, {"name", "固件更新"}, {"steps", QJsonArray{QJsonObject{{"type", "log"}, {"message", "x"}}}}},
        QJsonObject{{"id", "Other"}, {"name", "其他"}, {"steps", QJsonArray{QJsonObject{{"type", "log"}, {"message", "y"}}}}}}}};
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
    FlowStatusTile tile(QStringLiteral("流程状态 1"), &automation);
    tile.setProfileName(QStringLiteral("ac2"));
    QCOMPARE(shownTitle(tile), QStringLiteral("ac2"));
    tile.setMonitorSource([] { return QStringLiteral("等「OK」· 已等 1.0 s / 5 s"); });
    tile.show();
    QLabel *state = nullptr, *path = nullptr, *result = nullptr;
    for (QLabel *label : tile.findChildren<QLabel *>()) {
        const QString role = label->property("role").toString();
        if (role == QLatin1String("flowState")) state = label;
        if (role == QLatin1String("commandContent")) path = label;
        if (role == QLatin1String("flowResult")) result = label;
    }
    QVERIFY(state && path && result);
    QPushButton *run = nullptr, *stop = nullptr;
    for (QPushButton *button : tile.findChildren<QPushButton *>())
        (button->objectName() == QLatin1String("stopFlowButton") ? stop : run) = button;
    QVERIFY(run && stop);

    // 所有流程：空闲时没有「运行」，运行中显示位置和停止
    QCOMPARE(state->text(), QStringLiteral("● 空闲"));
    QVERIFY(!run->isVisible());
    tile.setRunningFlow(QStringLiteral("Other"));
    tile.setPath(QStringLiteral("其他 › 等待"));
    QCOMPARE(state->text(), QStringLiteral("● 运行中"));
    QCOMPARE(path->text(), QStringLiteral("其他 › 等待"));
    QVERIFY(stop->isVisible());
    QSignalSpy stopped(&tile, &FlowStatusTile::flowStopRequested);
    stop->click();
    QCOMPARE(stopped.size(), 1);
    QCOMPARE(stopped.first().first().toString(), QString());
    tile.setRunningFlow(QString());
    tile.setResult(QStringLiteral("Other"), QStringLiteral("「其他」成功"), true);
    QVERIFY(result->isVisible());
    QVERIFY(!stop->isVisible());

    // 只看「固件更新」：别的流程在跑时仍是空闲、「运行」不可点；结果只收它自己的
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"flowId", "Boot"}}}});
    QVERIFY(run->isVisible());
    QSignalSpy started(&tile, &FlowStatusTile::flowRequested);
    run->click();
    QCOMPARE(started.size(), 1);
    QCOMPARE(started.first().first().toString(), QStringLiteral("Boot"));
    tile.setRunningFlow(QStringLiteral("Other"));
    QCOMPARE(state->text(), QStringLiteral("● 空闲"));
    QVERIFY(!run->isEnabled());
    QVERIFY(!stop->isVisible());
    tile.setResult(QStringLiteral("Other"), QStringLiteral("「其他」失败"), false);
    tile.setRunningFlow(QStringLiteral("Boot"));
    QCOMPARE(state->text(), QStringLiteral("● 运行中"));
    QVERIFY(stop->isVisible() && !run->isVisible());
    stop->click();
    QCOMPARE(stopped.last().first().toString(), QStringLiteral("Boot"));
    tile.setRunningFlow(QString());
    tile.setResult(QStringLiteral("Boot"), QStringLiteral("「固件更新」成功"), true);
    QCOMPARE(result->text(), QStringLiteral("上次：「固件更新」成功"));
    QCOMPARE(tile.toJson().value("settings").toObject().value("flowId").toString(), QStringLiteral("Boot"));
}

// 流程状态控件同步显示传输文件缺失红字，共享变量或文件区变化时实时刷新
void TestNumberTile::flowStatusShowsFileProblems()
{
    QTemporaryFile existing;
    QVERIFY(existing.open());

    FileStore files;
    FileEntry entry;
    entry.name = QStringLiteral("flash_7583.bin");
    entry.path = existing.fileName();
    entry.tags = {QStringLiteral("7583")};
    files.add(entry);

    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{
        {"variables", QJsonObject{
            {"FLASH_TARGET", QJsonObject{{"value", "7583"}, {"static", true}}},
            {"EEPROM_TARGET", QJsonObject{{"value", "761"}, {"static", true}}},
        }},
        {"flows", QJsonArray{
            QJsonObject{
                {"id", "BootCheck"},
                {"name", "固件更新"},
                {"steps", QJsonArray{
                    QJsonObject{{"id", "传 Flash 固件"}, {"type", "transfer"}, {"file", "${FLASH_TARGET}"}, {"fileBy", "tag"}},
                    QJsonObject{{"id", "传 EEPROM 数据"}, {"type", "transfer"}, {"file", "${EEPROM_TARGET}"}, {"fileBy", "tag"}},
                }},
            },
        }},
    };
    QVERIFY2(automation.load(config, nullptr, &errors), qPrintable(errors.join('\n')));

    FlowStatusTile tile(QStringLiteral("流程状态 1"), &automation, &files);
    tile.show();
    auto *problem = tile.findChild<QLabel *>(QStringLiteral("flowFileProblem"));
    QVERIFY(problem);
    QCOMPARE(problem->property("role").toString(), QStringLiteral("hintError"));
    QVERIFY(problem->isVisible());
    QVERIFY(problem->text().contains(QStringLiteral("传 EEPROM 数据")));
    QVERIFY(problem->text().contains(QStringLiteral("761")));

    // 共享变量改成存在的标签：红字自动消失
    QVERIFY(automation.setSharedValue(QStringLiteral("EEPROM_TARGET"), QStringLiteral("7583")));
    QVERIFY(!problem->isVisible());

    // 再改成缺失的标签：红字重新出现
    QVERIFY(automation.setSharedValue(QStringLiteral("EEPROM_TARGET"), QStringLiteral("999")));
    QVERIFY(problem->isVisible());
    QVERIFY(problem->text().contains(QStringLiteral("999")));

    // 文件区补上对应标签的文件：红字消失
    FileEntry eeprom;
    eeprom.name = QStringLiteral("eeprom_999.bin");
    eeprom.path = existing.fileName();
    eeprom.tags = {QStringLiteral("999")};
    files.add(eeprom);
    QVERIFY(!problem->isVisible());
}

// 绑定的变量在别的方案里：输入框写明属于哪个方案，换过去就能改
void TestNumberTile::showsOwningProfile()
{
    Automation::AutomationStore automation;
    FileStore files;
    CommandStore commands;
    Automation::ProfileStore profiles(&automation, &files, &commands);
    QString error;
    const int other = profiles.create(QStringLiteral("ac2"), &error);
    QVERIFY2(other >= 0, qPrintable(error));
    profiles.switchTo(other);
    QStringList errors;
    QVERIFY(automation.load(QJsonObject{{"variables", QJsonObject{{"FLASH_TARGET", "7583"}}}}, nullptr, &errors));
    automation.share(QStringLiteral("FLASH_TARGET"));
    profiles.switchTo(other == 0 ? 1 : 0);

    NumberTile tile(QStringLiteral("输入框 1"), &automation, &commands);
    tile.setProfileStore(&profiles);
    tile.loadJson(QJsonObject{{"title", "输入框 1"}, {"settings", QJsonObject{{"variable", "FLASH_TARGET"}}}});
    auto *edit = tile.findChild<QLineEdit *>();
    QVERIFY(!edit->isEnabled());
    QCOMPARE(edit->placeholderText(), QStringLiteral("属于方案「ac2」"));
    QVERIFY(edit->text().isEmpty());
    profiles.switchTo(other);
    QVERIFY(edit->isEnabled());
    QCOMPARE(edit->text(), QStringLiteral("7583"));
}

QTEST_MAIN(TestNumberTile)
#include "tst_numbertile.moc"

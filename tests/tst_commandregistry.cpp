#include <QSignalSpy>
#include <QTest>

#include "data/commandregistry.h"

// 命令面板的命令登记(#9 第 2 阶段)：登记、动态命令、执行、最近使用、模糊搜索排序
class TestCommandRegistry : public QObject
{
    Q_OBJECT

private slots:
    void addAndExecute();
    void providersAndRemoveSource();
    void recentFirstWhenEmpty();
    void fuzzyRanking();
    void matchPositions();
    void disabledHidden();
};

namespace {
CommandRegistry::Command make(const QString &id, const QString &title, const QString &category = {},
                              std::function<void()> run = [] {})
{
    CommandRegistry::Command command;
    command.id = id;
    command.title = title;
    command.category = category;
    command.source = QStringLiteral("velix");
    command.run = std::move(run);
    return command;
}

QStringList ids(const QList<CommandRegistry::Match> &matches)
{
    QStringList result;
    for (const auto &match : matches)
        result.append(match.command.id);
    return result;
}
} // namespace

void TestCommandRegistry::addAndExecute()
{
    CommandRegistry registry;
    int runs = 0;
    QVERIFY(registry.add(make("velix.connect", "连接 / 断开", {}, [&runs] { ++runs; })));
    QVERIFY(!registry.add(make("velix.connect", "重复")));  // ID 重复不加
    QVERIFY(!registry.add(make("", "没有 ID")));
    QSignalSpy executed(&registry, &CommandRegistry::executed);
    QVERIFY(registry.execute("velix.connect"));
    QCOMPARE(runs, 1);
    QCOMPARE(executed.size(), 1);
    QVERIFY(!registry.execute("velix.missing"));
    QCOMPARE(registry.recent(), QStringList{"velix.connect"});
    QVERIFY(registry.setKeyText("velix.connect", "F5"));
    QCOMPARE(registry.search("").first().command.keyText, QStringLiteral("F5"));
    QVERIFY(!registry.setKeyText("velix.missing", "F6"));
    QCOMPARE(make("a", "运行", "流程").label(), QStringLiteral("流程: 运行"));
}

void TestCommandRegistry::providersAndRemoveSource()
{
    CommandRegistry registry;
    registry.add(make("velix.settings", "打开设置"));
    QStringList pages{"主页", "调试"};
    QString opened;
    registry.addProvider("velix", [&pages, &opened] {
        QList<CommandRegistry::Command> result;
        for (const QString &page : pages)
            result.append(make("velix.page." + page, page, "切换到页面", [&opened, page] { opened = page; }));
        result.append(make("velix.settings", "撞名的动态命令"));  // 跟固定命令撞了 ID：不要
        return result;
    });
    QCOMPARE(registry.all().size(), 3);
    registry.add(make("velix.after", "后登记的"));
    // 按登记先后排：固定命令、动态命令组交错时保持顺序
    QCOMPARE(registry.all().first().id, QStringLiteral("velix.settings"));
    QCOMPARE(registry.all().at(1).id, QStringLiteral("velix.page.主页"));
    QCOMPARE(registry.all().last().id, QStringLiteral("velix.after"));
    registry.removeSource("x");
    pages.append("曲线");  // 动态命令每次现取
    QCOMPARE(registry.all().size(), 5);
    QVERIFY(registry.execute("velix.page.曲线"));
    QCOMPARE(opened, QStringLiteral("曲线"));

    auto ext = make("acme.readAll", "读取全部寄存器", "Modbus");
    ext.source = "acme.modbus";
    registry.add(ext);
    registry.addProvider("acme.modbus", [] { return QList<CommandRegistry::Command>{make("acme.x", "X")}; });
    QVERIFY(registry.contains("acme.readAll"));
    registry.removeSource("acme.modbus");
    QVERIFY(!registry.contains("acme.readAll"));
    QVERIFY(!registry.find("acme.x", nullptr));
    QVERIFY(registry.find("velix.page.主页", nullptr));
}

void TestCommandRegistry::recentFirstWhenEmpty()
{
    CommandRegistry registry;
    for (const char *id : {"a", "b", "c", "d"})
        registry.add(make(id, QString::fromLatin1(id)));
    QCOMPARE(ids(registry.search("")), (QStringList{"a", "b", "c", "d"}));
    registry.execute("c");
    registry.execute("b");
    QCOMPARE(ids(registry.search("  ")), (QStringList{"b", "c", "a", "d"}));
    registry.setRecent({"d", "d", "", "x"});
    QCOMPARE(registry.recent(), (QStringList{"d", "x"}));
    QCOMPARE(ids(registry.search("")).first(), QStringLiteral("d"));
}

void TestCommandRegistry::fuzzyRanking()
{
    CommandRegistry registry;
    registry.add(make("exportCsv", "导出 CSV", "文件"));
    registry.add(make("exportConfig", "导出配置", "文件"));
    registry.add(make("openSettings", "打开设置"));
    registry.add(make("checkUpdates", "检查更新"));
    registry.add(make("toggleRecording", "开始 / 停止录制"));

    // 标题开头 > 中间：输入「导出」两个都中，按登记顺序
    QCOMPARE(ids(registry.search("导出")), (QStringList{"exportCsv", "exportConfig"}));
    // 分类也能搜
    QCOMPARE(ids(registry.search("文件")).size(), 2);
    // 不分大小写
    QCOMPARE(ids(registry.search("csv")), QStringList{"exportCsv"});
    // 字母依次出现也算(「导配」→ 导出配置)，排在连续子串后面
    QCOMPARE(ids(registry.search("导配")), QStringList{"exportConfig"});
    // 多个词：每个都要中
    QCOMPARE(ids(registry.search("导出 csv")), QStringList{"exportCsv"});
    QVERIFY(registry.search("导出 不存在").isEmpty());
    // 「设置」：「打开设置」中间的子串
    QCOMPARE(ids(registry.search("设置")), QStringList{"openSettings"});
    // 整段开头比中间子串分高
    QVERIFY(CommandRegistry::matchScore("停止录制", "停止") > CommandRegistry::matchScore("开始 / 停止录制", "停止"));
    QVERIFY(CommandRegistry::matchScore("开始 / 停止录制", "停止") > CommandRegistry::matchScore("开始停止录制", "停止"));
    QVERIFY(CommandRegistry::matchScore("开始停止录制", "停止") > CommandRegistry::matchScore("停一下再止", "停止"));
    QCOMPARE(CommandRegistry::matchScore("abc", "abd"), -1);

    // 名字对不上时按 ID 找(中文标题用英文搜)，排在名字匹配的后面
    QCOMPARE(ids(registry.search("checkupd")), QStringList{"checkUpdates"});
    registry.add(make("csvTools", "表格工具"));
    QCOMPARE(ids(registry.search("csv")), (QStringList{"exportCsv", "csvTools"}));
    QVERIFY(registry.search("csv").last().positions.isEmpty());

    // 同分的最近用过的在前
    registry.execute("exportConfig");
    QCOMPARE(ids(registry.search("导出")), (QStringList{"exportConfig", "exportCsv"}));
}

void TestCommandRegistry::matchPositions()
{
    QList<int> positions;
    QVERIFY(CommandRegistry::matchScore("Export Csv", "ec", &positions) > 0);
    QCOMPARE(positions, (QList<int>{0, 7}));  // 落在词首
    positions.clear();
    QVERIFY(CommandRegistry::matchScore("导出 CSV", "csv", &positions) > 0);
    QCOMPARE(positions, (QList<int>{3, 4, 5}));

    // 搜标题时位置换算到「分类: 标题」上
    CommandRegistry registry;
    registry.add(make("x", "打开设置", "首选项"));
    const auto matches = registry.search("打开");
    QCOMPARE(matches.size(), 1);
    QCOMPARE(matches.first().positions, (QList<int>{5, 6}));
}

void TestCommandRegistry::disabledHidden()
{
    CommandRegistry registry;
    bool connected = false;
    auto stop = make("stopFlow", "停止流程");
    stop.enabled = [&connected] { return connected; };
    int runs = 0;
    stop.run = [&runs] { ++runs; };
    registry.add(stop);
    QVERIFY(registry.search("").isEmpty());
    QVERIFY(registry.search("停止").isEmpty());
    QVERIFY(!registry.execute("stopFlow"));
    QCOMPARE(runs, 0);
    connected = true;
    QCOMPARE(registry.search("停止").size(), 1);
    QVERIFY(registry.execute("stopFlow"));
    QCOMPARE(runs, 1);
}

QTEST_GUILESS_MAIN(TestCommandRegistry)
#include "tst_commandregistry.moc"

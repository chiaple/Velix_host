// VS Code 式扩展(#9)第 1 阶段：清单解析与校验、权限、旧格式转换、扩展目录
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "comm/customprotocol.h"
#include "data/appplugin.h"
#include "data/extension.h"
#include "data/functiondefinition.h"
#include "data/tileextension.h"

using namespace Extension;

namespace {

void writeFile(const QString &path, const QByteArray &content = "// placeholder\n")
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(content);
}

// Issue #9 里的示例清单(网址类字段单独设置：测试文件里的原始字符串不能出现双斜杠，moc 会读错)
QJsonObject exampleManifest()
{
    const QByteArray text = R"json({
        "id": "acme.modbus-tools",
        "name": "Modbus 工具箱",
        "version": "1.2.0",
        "publisher": "acme",
        "engines": {"velix": ">=0.11"},
        "main": "extension.js",
        "activationEvents": ["onStartup", "onCommand:acme.readAll", "onView:acme.registers"],
        "permissions": ["channels:read", "device:send"],
        "contributes": {
            "commands": [{"command": "acme.readAll", "title": "读取全部寄存器", "category": "Modbus"}],
            "sidebarViews": [{"id": "acme.registers", "title": "寄存器", "icon": "icon.svg", "entry": "view.html"}],
            "tiles": [{"type": "acme.gauge", "title": "仪表(扩展)", "entry": "tile.html", "defaultSize": [60, 40]}],
            "protocols": [{"id": "acme.frame", "title": "ACME 帧", "parser": "parser.js"}],
            "flowSteps": [{"type": "acme.readReg", "title": "读寄存器", "handler": "steps.js"}],
            "functions": [{"id": "acme.kalman", "title": "卡尔曼滤波", "script": "kalman.js"}],
            "configuration": [{"key": "acme.slaveId", "type": "number", "default": 1, "title": "从站地址"},
                              {"key": "acme.mode", "type": "enum", "enum": ["RTU", "ASCII"], "default": "RTU", "title": "模式"}],
            "statusBar": [{"id": "acme.status", "text": "就绪", "command": "acme.readAll"}],
            "keybindings": [{"command": "acme.readAll", "key": "Ctrl+Shift+R"}]
        }
    })json";
    return QJsonDocument::fromJson(text).object();
}

void writeExampleFiles(const QString &dir)
{
    for (const char *name : {"extension.js", "view.html", "tile.html", "parser.js", "steps.js", "kalman.js", "icon.svg"})
        writeFile(QDir(dir).filePath(QString::fromLatin1(name)));
}

// 改清单里的一处后解析，返回出错信息(全部连在一起)
QString errorsAfter(const std::function<void(QJsonObject &)> &edit, const QString &dir = QString())
{
    QJsonObject json = exampleManifest();
    edit(json);
    QStringList errors;
    Manifest m;
    if (Manifest::parse(json, dir, &m, &errors))
        return QString();
    return errors.join(QLatin1Char('\n'));
}

QJsonObject contributes(const QJsonObject &json) { return json.value("contributes").toObject(); }

void setContribution(QJsonObject &json, const QString &key, const QJsonArray &items)
{
    QJsonObject c = contributes(json);
    c.insert(key, items);
    json.insert("contributes", c);
}

} // namespace

class TestExtension : public QObject
{
    Q_OBJECT

private slots:
    // 第 4 阶段：扩展的面板 / 控件转成现有网页宿主用的格式，放进两个仓库的「扩展提供」列表
    void viewsAndTilesForWebHosts()
    {
        QTemporaryDir dir;
        writeExampleFiles(dir.path());
        writeFile(QDir(dir.path()).filePath("view.html"), "<h1>寄存器</h1>");
        Manifest m;
        QStringList errors;
        QJsonObject json = exampleManifest();
        json.insert("permissions", QJsonArray{"channels:read", "device:send", "frames:read", "network"});
        QVERIFY2(Manifest::parse(json, dir.path(), &m, &errors), qPrintable(errors.join('\n')));

        const AppPlugin view = toAppPlugin(m, m.contributes.sidebarViews.first());
        QCOMPARE(view.id, QStringLiteral("acme.registers"));
        QCOMPARE(view.tabTitle().contains(QStringLiteral("寄存器")), true);
        QCOMPARE(view.kind, QStringLiteral("local_app"));
        QCOMPARE(view.html, QStringLiteral("<h1>寄存器</h1>"));  // 读入口文件
        QCOMPARE(view.dirPath, dir.path());
        // 面板宿主不认识 frames:read：不带
        QCOMPARE(view.permissions, (QStringList{"channels:read", "device:send", "network"}));

        SidebarView web;
        web.id = "acme.docs";
        web.title = "文档";
        web.url = QStringLiteral("https:") + "//docs.example.com/start";
        web.icon = "📘";
        const AppPlugin webView = toAppPlugin(m, web);
        QVERIFY(webView.isWebApp());
        QCOMPARE(webView.allowedDomains, QStringList{"docs.example.com"});
        QCOMPARE(webView.iconGlyph, QStringLiteral("📘"));

        const TileExtension tile = toTileExtension(m, m.contributes.tiles.first());
        QCOMPARE(tile.id, QStringLiteral("acme.gauge"));
        QCOMPARE(tile.name, QStringLiteral("仪表(扩展)"));
        QCOMPARE(tile.category, QStringLiteral("Modbus 工具箱"));  // 没写分类：用扩展名
        QCOMPARE(tile.entry, QStringLiteral("tile.html"));
        QCOMPARE(tile.dirPath, dir.path());
        QCOMPARE(tile.defaultSize, QSize(60, 40));
        QCOMPARE(tile.permissions, (QStringList{"channels:read", "device:send", "frames:read", "network"}));

        // 仓库：扩展提供的只在内存里，find 找得到，不算「装上的」，不进控件目录
        QTemporaryDir root;
        AppPluginStore plugins(root.filePath("plugins"));
        QSignalSpy pluginsChanged(&plugins, &AppPluginStore::changed);
        plugins.setProvided({view});
        QCOMPARE(pluginsChanged.size(), 1);
        QVERIFY(plugins.find("acme.registers").has_value());
        QVERIFY(!plugins.isInstalled("acme.registers"));
        QVERIFY(plugins.installed().isEmpty());
        // 面板的页面状态存在隐藏目录里，重新扫描插件目录时不会被当成插件
        QVERIFY(plugins.savePluginState("acme.registers", QJsonObject{{"x", 1}}));
        QCOMPARE(plugins.loadPluginState("acme.registers").value("x").toInt(), 1);
        QVERIFY(QFile::exists(root.filePath("plugins/.extension-pages/acme.registers.json")));
        plugins.reload();
        QVERIFY(plugins.installed().isEmpty());

        TileExtensionStore tiles(root.filePath("tiles"));
        QSignalSpy upserted(&tiles, &TileExtensionStore::extensionUpserted);
        tiles.setProvided({tile});
        QCOMPARE(upserted.size(), 1);
        QVERIFY(tiles.find("acme.gauge").has_value());
        QVERIFY(tiles.extensions().isEmpty());  // 开发工作室里不出现
        QCOMPARE(tiles.allTiles().size(), 1);
        tiles.setProvided({});
        QCOMPARE(upserted.size(), 2);  // 去掉的也通知一次(工作台上的控件显示「找不到」)
        QVERIFY(!tiles.find("acme.gauge").has_value());

        // replaces：取代用户自己导入的旧控件。加载时删掉旧控件，布局里的旧 ID 改用扩展控件
        TileExtension old = TileExtensionStore::createStarterTemplate(QStringLiteral("old-gauge"), QStringLiteral("旧仪表"), QStringLiteral("blank"));
        QVERIFY(tiles.installOrUpdate(old));
        QCOMPARE(tiles.resolveId("old-gauge"), QStringLiteral("old-gauge"));
        QSignalSpy removed(&tiles, &TileExtensionStore::extensionRemoved);
        TileExtension replacing = tile;
        replacing.replaces = {QStringLiteral("old-gauge")};
        tiles.setProvided({replacing});
        QCOMPARE(removed.size(), 1);
        QVERIFY(tiles.extensions().isEmpty());
        QVERIFY(!QFileInfo::exists(root.filePath("tiles/old-gauge")));
        QCOMPARE(tiles.resolveId("old-gauge"), QStringLiteral("acme.gauge"));
        QCOMPARE(tiles.resolveId("other"), QStringLiteral("other"));
    }

    // 协议、function、流程步骤的附加项，以及转成自定义协议 / function 定义
    void protocolsFunctionsAndSteps()
    {
        QTemporaryDir dir;
        writeExampleFiles(dir.path());
        writeFile(QDir(dir.path()).filePath("parser.js"),
                  "function parse(bytes) {\n"
                  "    if (bytes.length < 3) return;\n"
                  "    if (bytes[0] !== 0xAA) return {skip: 1};\n"
                  "    return {length: 3, values: [bytes[1], bytes[2] / 10]};\n"
                  "}\n");
        writeFile(QDir(dir.path()).filePath("kalman.js"), "function tick(ctx) { return {x: 1, p: 2}; }\n");
        QJsonObject json = exampleManifest();
        setContribution(json, "protocols", QJsonArray{QJsonObject{
            {"id", "acme.frame"}, {"title", "ACME 帧"}, {"parser", "parser.js"},
            {"channels", QJsonArray{"转速[rpm]", QJsonObject{{"name", "电流"}, {"unit", "A"}}}}}});
        setContribution(json, "functions", QJsonArray{QJsonObject{
            {"id", "acme.kalman"}, {"title", "卡尔曼滤波"}, {"script", "kalman.js"},
            {"outputs", QJsonArray{QJsonObject{{"key", "x"}, {"name", "估计值"}}, "协方差"}}}});
        setContribution(json, "flowSteps", QJsonArray{QJsonObject{
            {"type", "acme.readReg"}, {"title", "读寄存器"}, {"handler", "steps.js"}, {"description", "读一个寄存器"},
            {"params", QJsonArray{QJsonObject{{"name", "address"}, {"title", "地址"}, {"type", "number"}, {"default", 1}},
                                  QJsonObject{{"name", "mode"}, {"type", "enum"}, {"enum", QJsonArray{"RTU", "ASCII"}}}}}}});
        Manifest m;
        QStringList errors;
        QVERIFY2(Manifest::parse(json, dir.path(), &m, &errors), qPrintable(errors.join('\n')));

        const Protocol &protocol = m.contributes.protocols.first();
        QCOMPARE(protocol.channels.size(), 2);
        QCOMPARE(protocol.channels.at(0).name, QStringLiteral("转速"));
        QCOMPARE(protocol.channels.at(0).unit, QStringLiteral("rpm"));
        QCOMPARE(protocol.channels.at(1).unit, QStringLiteral("A"));
        const FlowStep &step = m.contributes.flowSteps.first();
        QCOMPARE(step.description, QStringLiteral("读一个寄存器"));
        QCOMPARE(step.params.size(), 2);
        QCOMPARE(step.params.at(0).type, QStringLiteral("number"));
        QCOMPARE(step.params.at(0).defaultValue.toInt(), 1);
        QCOMPARE(step.params.at(1).enumValues, (QStringList{"RTU", "ASCII"}));
        // 写回 JSON 再读一遍，附加项不丢
        Manifest again;
        QVERIFY(Manifest::parse(m.toJson(), dir.path(), &again, &errors));
        QCOMPARE(again.contributes.flowSteps.first().params.size(), 2);
        QCOMPARE(again.contributes.functions.first().outputs.first().key, QStringLiteral("x"));
        QCOMPARE(again.contributes.protocols.first().channels.size(), 2);

        // 协议 → 脚本格式的自定义协议，真的能解析
        CustomProtocolDefinition definition;
        QVERIFY(toCustomProtocol(m, protocol, &definition));
        QCOMPARE(definition.name, QStringLiteral("ACME 帧"));
        QCOMPARE(definition.format, CustomFormat::Script);
        QCOMPARE(definition.channels().size(), 2);
        auto parser = definition.makeParser();
        const QByteArray bytes("\xAA\x07\x0F", 3);
        const Match match = parser->probe(bytes);
        QCOMPARE(match.length, 3);
        const Message message = parser->take(bytes, match.length);
        QCOMPARE(message.kind, Message::Kind::Frame);
        QCOMPARE(message.values, (QList<float>{7.0f, 1.5f}));

        // function → 定义：代码、输出(key 不写跟名字一样)
        FunctionDefinition function;
        QVERIFY(toFunctionDefinition(m, m.contributes.functions.first(), &function));
        QCOMPARE(function.name, QStringLiteral("卡尔曼滤波"));
        QVERIFY(function.code.contains("function tick"));
        QCOMPARE(function.outputs.size(), 2);
        QCOMPARE(function.outputs.at(0).key, QStringLiteral("x"));
        QCOMPARE(function.outputs.at(1).key, QStringLiteral("协方差"));

        // 没写输出：一个 value
        Function bare{"acme.bare", "直通", "kalman.js", {}, {}};
        QVERIFY(toFunctionDefinition(m, bare, &function));
        QCOMPARE(function.outputs.size(), 1);
        QCOMPARE(function.outputs.first().key, QStringLiteral("value"));

        // 文件读不了：报出来
        QString error;
        Protocol missing{"acme.missing", "缺文件", "nope.js", {}};
        QVERIFY(!toCustomProtocol(m, missing, &definition, &error));
        QVERIFY(error.contains("nope.js"));

        // 写错的附加项
        QVERIFY(errorsAfter([](QJsonObject &j) {
            setContribution(j, "flowSteps", QJsonArray{QJsonObject{{"type", "acme.s"}, {"title", "x"}, {"handler", "steps.js"},
                {"params", QJsonArray{QJsonObject{{"name", "1bad"}, {"type", "date"}}}}}});
        }).contains("1bad"));
        QVERIFY(errorsAfter([](QJsonObject &j) {
            setContribution(j, "flowSteps", QJsonArray{QJsonObject{{"type", "acme.s"}, {"title", "x"}, {"handler", "steps.js"},
                {"params", QJsonArray{QJsonObject{{"name", "m"}, {"type", "enum"}}}}}});
        }).contains("enum"));
        QVERIFY(errorsAfter([](QJsonObject &j) {
            setContribution(j, "protocols", QJsonArray{QJsonObject{{"id", "acme.p"}, {"title", "x"}, {"parser", "parser.js"},
                {"channels", QJsonArray{"a", "a"}}}});
        }).contains("重复"));
    }

    void parsesIssueExample()
    {
        QTemporaryDir dir;
        writeExampleFiles(dir.path());
        Manifest m;
        QStringList errors;
        QVERIFY2(Manifest::parse(exampleManifest(), dir.path(), &m, &errors), qPrintable(errors.join('\n')));
        QCOMPARE(m.id, QStringLiteral("acme.modbus-tools"));
        QCOMPARE(m.publisher, QStringLiteral("acme"));
        QCOMPARE(m.contributes.commands.size(), 1);
        QCOMPARE(m.contributes.commands.first().category, QStringLiteral("Modbus"));
        QCOMPARE(m.contributes.sidebarViews.first().entry, QStringLiteral("view.html"));
        QCOMPARE(m.contributes.tiles.first().defaultSize, QSize(60, 40));
        QCOMPARE(m.contributes.tiles.first().minSize, QSize(24, 16));  // 默认
        QCOMPARE(m.contributes.protocols.first().parser, QStringLiteral("parser.js"));
        QCOMPARE(m.contributes.flowSteps.first().type, QStringLiteral("acme.readReg"));
        QCOMPARE(m.contributes.functions.first().script, QStringLiteral("kalman.js"));
        QCOMPARE(m.contributes.configuration.size(), 2);
        QCOMPARE(m.contributes.configuration.at(1).enumValues, (QStringList{"RTU", "ASCII"}));
        QCOMPARE(m.contributes.keybindings.first().key, QStringLiteral("Ctrl+Shift+R"));
        QCOMPARE(m.permissions, (QStringList{"channels:read", "device:send"}));

        // 写回去再读，内容不变
        Manifest again;
        QVERIFY2(Manifest::parse(m.toJson(), dir.path(), &again, &errors), qPrintable(errors.join('\n')));
        QCOMPARE(again.toJson(), m.toJson());

        // 从文件夹读
        QFile f(QDir(dir.path()).filePath("manifest.json"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(exampleManifest()).toJson());
        f.close();
        Manifest loaded;
        QVERIFY2(Manifest::load(dir.path(), &loaded, &errors), qPrintable(errors.join('\n')));
        QCOMPARE(loaded.dirPath, dir.path());
    }

    void reportsMistakes()
    {
        QTemporaryDir dir;
        writeExampleFiles(dir.path());
        auto has = [](const QString &errors, const QString &part) {
            if (!errors.contains(part))
                qWarning().noquote() << "期望出错信息包含" << part << "实际：" << errors;
            return errors.contains(part);
        };

        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["id"] = "ModbusTools"; }), QStringLiteral("id")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["version"] = "1.2"; }), QStringLiteral("version")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["publisher"] = "other"; }), QStringLiteral("publisher")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["permissions"] = QJsonArray{"root"}; }), QStringLiteral("root")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["engines"] = QJsonObject{{"velix", "newest"}}; }),
                    QStringLiteral("engines.velix")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j.remove("main"); }), QStringLiteral("main")));
        // 贡献项 ID 要以发布者开头，扩展内不重复
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "commands", QJsonArray{QJsonObject{{"command", "connect"}, {"title", "连接"}}});
                        j["activationEvents"] = QJsonArray{};
                        QJsonObject c = contributes(j);
                        c.remove("statusBar");
                        c.remove("keybindings");
                        j["contributes"] = c;
                    }),
                    QStringLiteral("acme.")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "functions", QJsonArray{QJsonObject{{"id", "acme.readAll"}, {"title", "x"}, {"script", "kalman.js"}}});
                    }, dir.path()),
                    QStringLiteral("重复")));
        // 文件路径：不能跳出扩展文件夹，文件要存在
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["main"] = "../escape.js"; }, dir.path()), QStringLiteral("..")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["main"] = QDir::rootPath() + "etc/x.js"; }, dir.path()),
                    QStringLiteral("相对路径")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["main"] = "missing.js"; }, dir.path()), QStringLiteral("missing.js")));
        // 侧边栏面板：entry 和 url 二选一；打开网页要 network 权限
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "sidebarViews", QJsonArray{QJsonObject{{"id", "acme.v"}, {"title", "v"}}});
                    }),
                    QStringLiteral("entry")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "sidebarViews", QJsonArray{QJsonObject{
                            {"id", "acme.v"}, {"title", "v"}, {"url", QStringLiteral("https:") + "//example.com/"}}});
                        j["activationEvents"] = QJsonArray{};
                    }),
                    QStringLiteral("network")));
        // 设置项：默认值跟类型一致
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "configuration", QJsonArray{QJsonObject{
                            {"key", "acme.mode"}, {"type", "enum"}, {"enum", QJsonArray{"RTU"}}, {"default", "TCP"}, {"title", "模式"}}});
                    }),
                    QStringLiteral("可选值")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "configuration", QJsonArray{QJsonObject{
                            {"key", "acme.n"}, {"type", "number"}, {"default", "1"}, {"title", "n"}}});
                    }),
                    QStringLiteral("数字")));
        // 快捷键：命令要声明过、写法要对
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "keybindings", QJsonArray{QJsonObject{{"command", "acme.nothing"}, {"key", "Ctrl+K"}}});
                    }),
                    QStringLiteral("acme.nothing")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "keybindings", QJsonArray{QJsonObject{{"command", "acme.readAll"}, {"key", "Ctrl+Shit+R"}}});
                    }),
                    QStringLiteral("快捷键")));
        // 启动时机：引用的东西要声明过，写法要认得
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["activationEvents"] = QJsonArray{"onCommand:acme.gone"}; }),
                    QStringLiteral("acme.gone")));
        QVERIFY(has(errorsAfter([](QJsonObject &j) { j["activationEvents"] = QJsonArray{"onBoot"}; }),
                    QStringLiteral("onBoot")));
        // 控件默认尺寸不能小于最小尺寸
        QVERIFY(has(errorsAfter([](QJsonObject &j) {
                        setContribution(j, "tiles", QJsonArray{QJsonObject{
                            {"type", "acme.t"}, {"title", "t"}, {"entry", "tile.html"},
                            {"defaultSize", QJsonArray{10, 10}}, {"minSize", QJsonArray{20, 20}}}});
                    }),
                    QStringLiteral("minSize")));
    }

    void engineCompatibility()
    {
        Manifest m;
        m.engine = QStringLiteral(">=0.11");
        QVERIFY(!m.isCompatibleWith("0.10.9"));
        QVERIFY(m.isCompatibleWith("0.11.0"));
        QVERIFY(m.isCompatibleWith("v0.12.1"));
        m.engine = QStringLiteral("^0.11.2");  // 0.x：次版本也要相同
        QVERIFY(m.isCompatibleWith("0.11.5"));
        QVERIFY(!m.isCompatibleWith("0.11.1"));
        QVERIFY(!m.isCompatibleWith("0.12.0"));
        m.engine = QStringLiteral("^1.2");
        QVERIFY(m.isCompatibleWith("1.9.0"));
        QVERIFY(!m.isCompatibleWith("2.0.0"));
        m.engine = QStringLiteral("0.11.0");
        QVERIFY(m.isCompatibleWith("0.11.0"));
        QVERIFY(!m.isCompatibleWith("0.11.1"));
        m.engine = QStringLiteral("*");
        QVERIFY(m.isCompatibleWith("0.1.0"));
        QCOMPARE(compareVersions("0.10.0", "0.9.9"), 1);
        QCOMPARE(compareVersions("v1.0.0-beta", "1.0.0"), 0);
    }

    // 旧的侧边栏应用插件、自定义控件读的时候转换成扩展：面板 / 控件都在，控件保留 custom:<id> 类型名
    void convertsLegacyPlugins()
    {
        Catalog catalog;
        for (const AppPlugin &plugin : AppPluginStore::builtInCatalog()) {
            const Manifest m = Manifest::fromAppPlugin(plugin);
            QVERIFY2(isValidExtensionId(m.id), qPrintable(m.id));
            QVERIFY(m.id.startsWith(QStringLiteral("velix.")));
            QCOMPARE(m.legacySource, QStringLiteral("appPlugin"));
            QCOMPARE(m.contributes.sidebarViews.size(), 1);
            const SidebarView &view = m.contributes.sidebarViews.first();
            if (plugin.isWebApp())
                QCOMPARE(view.url, plugin.url);
            else
                QVERIFY(!view.html.isEmpty() || !view.entry.isEmpty());
            QCOMPARE(m.permissions, plugin.permissions);
            QVERIFY2(catalog.add(m), qPrintable(m.id));
        }

        TileExtension tile;
        tile.id = QStringLiteral("my_gauge");
        tile.name = QStringLiteral("我的仪表");
        tile.html = QStringLiteral("<html></html>");
        tile.defaultSize = QSize(50, 30);
        const Manifest m = Manifest::fromTileExtension(tile);
        QCOMPARE(m.id, QStringLiteral("local.my_gauge"));
        QCOMPARE(m.contributes.tiles.size(), 1);
        QCOMPARE(m.contributes.tiles.first().legacyType, QStringLiteral("custom:my_gauge"));
        QCOMPARE(m.contributes.tiles.first().defaultSize, QSize(50, 30));
        QVERIFY(catalog.add(m));
        QCOMPARE(catalog.ownerOf(QStringLiteral("custom:my_gauge"))->id, m.id);
    }

    // 扫描扩展文件夹：读不了的记下原因、不影响别的；不同扩展的贡献项 ID 撞了，后来的不收
    void catalogLoadsFolders()
    {
        QTemporaryDir root;
        const QString good = QDir(root.path()).filePath("a-good");
        writeExampleFiles(good);
        writeFile(QDir(good).filePath("manifest.json"), QJsonDocument(exampleManifest()).toJson());

        const QString clash = QDir(root.path()).filePath("b-clash");  // 同一发布者的另一个扩展，命令重名
        QJsonObject other = exampleManifest();
        other["id"] = "acme.other";
        writeExampleFiles(clash);
        writeFile(QDir(clash).filePath("manifest.json"), QJsonDocument(other).toJson());

        const QString broken = QDir(root.path()).filePath("c-broken");
        writeFile(QDir(broken).filePath("manifest.json"), "{ not json");

        Catalog catalog;
        QCOMPARE(catalog.loadFolder(root.path()), 1);
        QCOMPARE(catalog.extensions().size(), 1);
        QVERIFY(catalog.find("acme.modbus-tools"));
        QCOMPARE(catalog.ownerOf("acme.readAll")->id, QStringLiteral("acme.modbus-tools"));
        QCOMPARE(catalog.problems().size(), 2);
        QVERIFY(catalog.problems().at(0).errors.join(' ').contains(QStringLiteral("acme.modbus-tools")));
        QVERIFY(catalog.problems().at(1).errors.join(' ').contains(QStringLiteral("JSON")));
    }

    void permissionsAreDescribed()
    {
        for (const QString &p : knownPermissions())
            QVERIFY2(permissionLabel(p) != p, qPrintable(p));
        QVERIFY(isDangerousPermission("device:send"));
        QVERIFY(isDangerousPermission("network"));
        QVERIFY(!isDangerousPermission("theme:read"));
        QVERIFY(!isSafeRelativePath("a/../../b"));
        QVERIFY(!isSafeRelativePath("C:/x.js"));
        QVERIFY(isSafeRelativePath("ui/view.html"));
    }

    void unifiedVxextPackagingAndInstall()
    {
        QTemporaryDir srcDir;
        QTemporaryDir extRoot;
        QVERIFY(srcDir.isValid() && extRoot.isValid());

        writeExampleFiles(srcDir.path());
        const QByteArray iconBytes("\x89PNG\r\n\x1a\n\x00\x01", 10);
        writeFile(QDir(srcDir.path()).filePath("icon.svg"), iconBytes);
        writeFile(QDir(srcDir.path()).filePath("velix.d.ts"), "export {};\n");
        QJsonObject json = exampleManifest();
        QJsonObject c = json.value("contributes").toObject();
        QJsonArray views = c.value("sidebarViews").toArray();
        QJsonObject v0 = views.at(0).toObject();
        v0.insert("userAgent", "desktop");
        views[0] = v0;
        c.insert("sidebarViews", views);
        json.insert("contributes", c);
        writeFile(QDir(srcDir.path()).filePath("manifest.json"), QJsonDocument(json).toJson());

        Manifest loaded;
        QStringList errs;
        QVERIFY2(Manifest::load(srcDir.path(), &loaded, &errs), qPrintable(errs.join('\n')));
        QCOMPARE(loaded.contributes.sidebarViews.first().userAgent, QStringLiteral("desktop"));

        QString err;
        const QJsonObject pkg = exportPackageToJson(loaded, &err);
        QVERIFY2(!pkg.isEmpty(), qPrintable(err));
        QCOMPARE(pkg.value("velixExtension").toInt(), 2);
        QVERIFY(!pkg.value("files").toObject().contains("velix.d.ts"));

        Manifest parsed;
        QMap<QString, QByteArray> parsedFiles;
        QVERIFY2(parsePackageJson(pkg, &parsed, &parsedFiles, &err), qPrintable(err));
        QCOMPARE(parsed.id, QStringLiteral("acme.modbus-tools"));
        QCOMPARE(parsedFiles.value("icon.svg"), iconBytes);

        QVERIFY2(installPackage(extRoot.path(), parsed, parsedFiles, &err), qPrintable(err));
        const QString installedDir = QDir(extRoot.path()).filePath("acme.modbus-tools");
        Manifest reloaded;
        QVERIFY2(Manifest::load(installedDir, &reloaded, &errs), qPrintable(errs.join('\n')));
        QCOMPARE(reloaded.contributes.sidebarViews.first().userAgent, QStringLiteral("desktop"));

        // 从本地扩展目录安装另一个副本验证 installFromFolder
        QTemporaryDir extRoot2;
        QVERIFY(extRoot2.isValid());
        QString installedId;
        QVERIFY2(installFromFolder(extRoot2.path(), installedDir, &installedId, &err), qPrintable(err));
        QCOMPARE(installedId, QStringLiteral("acme.modbus-tools"));

        // 测试启停状态持久化
        const QString disabledKey = QStringLiteral("test/extensions/disabled");
        QVERIFY(!isDisabled(installedId, disabledKey));
        setDisabled(installedId, true, disabledKey);
        QVERIFY(isDisabled(installedId, disabledKey));
        QCOMPARE(disabledIds(disabledKey), QStringList{installedId});
        setDisabled(installedId, false, disabledKey);
        QVERIFY(!isDisabled(installedId, disabledKey));

        QVERIFY2(uninstall(extRoot.path(), installedId, &err), qPrintable(err));
        QVERIFY(!QDir(installedDir).exists());
    }

    void legacyVxextCompatAndMigration()
    {
        QTemporaryDir legacyRoot;
        QTemporaryDir extRoot;
        QVERIFY(legacyRoot.isValid() && extRoot.isValid());

        // 1. 构建一个旧版 v1 应用插件并打包，验证 Extension::parsePackageJson 能向下兼容解析
        AppPlugin legacyLocal;
        legacyLocal.id = QStringLiteral("old-calc");
        legacyLocal.name = QStringLiteral("旧版计算器");
        legacyLocal.shortTitle = QStringLiteral("计算");
        legacyLocal.kind = QStringLiteral("local_app");
        legacyLocal.html = QStringLiteral("<html><body>calc</body></html>");
        legacyLocal.permissions = {QStringLiteral("storage")};
        legacyLocal.enabled = false;

        AppPluginStore legacyStore(legacyRoot.path());
        QString err;
        QVERIFY2(legacyStore.installOrUpdate(legacyLocal, {}, &err), qPrintable(err));
        QVERIFY(legacyStore.savePluginState(legacyLocal.id, QJsonObject{{QStringLiteral("mode"), 2}}));

        const QJsonObject legacyPkg = legacyStore.exportPackageToJson(legacyLocal.id, &err);
        QVERIFY2(!legacyPkg.isEmpty(), qPrintable(err));
        Manifest compatManifest;
        QMap<QString, QByteArray> compatFiles;
        QVERIFY2(parsePackageJson(legacyPkg, &compatManifest, &compatFiles, &err), qPrintable(err));
        QCOMPARE(compatManifest.id, QStringLiteral("local.old-calc"));
        QVERIFY(compatManifest.legacySource.isEmpty());
        QCOMPARE(compatManifest.contributes.sidebarViews.size(), 1);
        QVERIFY(compatFiles.contains(QStringLiteral("index.html")));

        // 2. 自动迁移旧版用户插件至统一扩展目录（并保留停用状态与插件持久化数据）
        const QString disabledKey = QStringLiteral("test/extensions/disabled_migrate");
        setDisabled(QStringLiteral("local.old-calc"), false, disabledKey);
        const QStringList migrated = migrateLegacyAppPlugins(&legacyStore, extRoot.path(), disabledKey);
        QCOMPARE(migrated, QStringList{QStringLiteral("旧版计算器")});
        QVERIFY(!legacyStore.isInstalled(QStringLiteral("old-calc")));
        QVERIFY(isDisabled(QStringLiteral("local.old-calc"), disabledKey));
        setDisabled(QStringLiteral("local.old-calc"), false, disabledKey);

        Manifest migratedManifest;
        QStringList errs;
        QVERIFY2(Manifest::load(QDir(extRoot.path()).filePath("local.old-calc"), &migratedManifest, &errs),
                 qPrintable(errs.join('\n')));
        const QJsonObject migratedState = legacyStore.loadPluginState(QStringLiteral("local.old-calc"));
        QCOMPARE(migratedState.value(QStringLiteral("mode")).toInt(), 2);

        // 3. 验证内置推荐市场条目均合法且可无损安装
        const QList<CatalogItem> marketItems = builtInMarketplaceItems();
        QVERIFY(marketItems.size() >= 7);
        for (const CatalogItem &item : marketItems) {
            QVERIFY(item.manifest.id.startsWith(QStringLiteral("velix.")));
            QVERIFY(item.manifest.legacySource.isEmpty());
            const AppPlugin roundTripped = toAppPlugin(item.manifest, item.manifest.contributes.sidebarViews.first());
            if (roundTripped.isWebApp() && roundTripped.id == QLatin1String("velix.mini-browser"))
                QCOMPARE(roundTripped.allowedDomains, QStringList{QStringLiteral("*")});
        }
    }

    void hostDtsScaffoldAndSvgIcon()
    {
        const QString dts = hostTypeDefinitions();
        QVERIFY(dts.contains(QStringLiteral("interface VelixHostApi")));
        QVERIFY(dts.contains(QStringLiteral("fetch(url: string")));
        QVERIFY(dts.contains(QStringLiteral("showInputBox(")));
        QVERIFY(dts.contains(QStringLiteral("showQuickPick")));
        QVERIFY(dts.contains(QStringLiteral("setStatusBarItem(")));
        QVERIFY(dts.contains(QStringLiteral("function require(relativePath: string)")));

        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString target = root.filePath(QStringLiteral("local.demo-ext"));
        QString err;
        QVERIFY2(createStarterExtension(target, QStringLiteral("local.demo-ext"), QStringLiteral("示范扩展"), &err),
                 qPrintable(err));
        QVERIFY(QFile::exists(QDir(target).filePath(QStringLiteral("manifest.json"))));
        QVERIFY(QFile::exists(QDir(target).filePath(QStringLiteral("extension.js"))));
        QVERIFY(QFile::exists(QDir(target).filePath(QStringLiteral("helper.js"))));
        QVERIFY(QFile::exists(QDir(target).filePath(QStringLiteral("velix-host.d.ts"))));

        Manifest loaded;
        QStringList errs;
        QVERIFY2(Manifest::load(target, &loaded, &errs), qPrintable(errs.join('\n')));
        const QJsonObject pkg = exportPackageToJson(loaded, &err);
        QVERIFY(!pkg.isEmpty());
        QVERIFY(!pkg.value(QStringLiteral("files")).toObject().contains(QStringLiteral("velix-host.d.ts")));

        // 验证 sidebarViews SVG 文件路径解析为 iconPath
        QTemporaryDir iconDir;
        writeFile(iconDir.filePath(QStringLiteral("icon.svg")), "<svg></svg>");
        writeFile(iconDir.filePath(QStringLiteral("view.html")), "<html></html>");
        Manifest iconManifest;
        iconManifest.id = QStringLiteral("acme.icon-test");
        iconManifest.publisher = QStringLiteral("acme");
        iconManifest.name = QStringLiteral("图标测试");
        iconManifest.version = QStringLiteral("1.0.0");
        iconManifest.dirPath = iconDir.path();
        SidebarView sv;
        sv.id = QStringLiteral("acme.view");
        sv.title = QStringLiteral("视图");
        sv.icon = QStringLiteral("icon.svg");
        sv.entry = QStringLiteral("view.html");
        const AppPlugin converted = toAppPlugin(iconManifest, sv);
        QCOMPARE(converted.iconPath, QDir(iconDir.path()).filePath(QStringLiteral("icon.svg")));
        QVERIFY(converted.iconGlyph.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestExtension)
#include "tst_extension.moc"

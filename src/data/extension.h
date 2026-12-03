#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariantMap>

class AppPluginStore;
struct AppPlugin;
struct CustomProtocolDefinition;
struct FunctionDefinition;
struct TileExtension;

// VS Code 式扩展(#9)：一个扩展包 = 文件夹里的 manifest.json + JS / HTML / 图标等文件。
// manifest.json 用 contributes 声明要往软件里添加什么(命令、侧边栏面板、工作台控件、协议、流程步骤、
// function、设置项、状态栏项、快捷键)，用 permissions 申请能用的接口。
//
// 这里只负责读清单、校验、管理加载到的扩展(属于 velixcore，不依赖界面)；
// 运行扩展的 JS、把面板和控件放进界面是后面阶段的事。
//
//   {"id": "acme.modbus-tools", "name": "Modbus 工具箱", "version": "1.2.0",
//    "engines": {"velix": ">=0.11"}, "main": "extension.js",
//    "activationEvents": ["onCommand:acme.readAll"], "permissions": ["device:send"],
//    "contributes": {"commands": [{"command": "acme.readAll", "title": "读取全部寄存器"}]}}
//
// 扩展 ID 是「发布者.名称」；contributes 里各项的 ID 必须以「发布者.」开头，不跟内置功能和别的发布者撞名。
namespace Extension {

struct Command
{
    QString command;   // acme.readAll
    QString title;
    QString category;  // 命令面板里显示在标题前面，可以不写
};

struct SidebarView
{
    QString id;
    QString title;
    QString icon;   // 图标文件(相对路径)，或者一个字符(旧插件转换来的)
    QString entry;  // 本地网页(相对路径)；跟 url 二选一
    QString url;    // 网页地址(http / https)
    QString html;   // 旧插件转换来的内嵌网页(没有文件)
    QStringList allowedDomains;  // 可选：限制跳转域名白名单（["*"] 表示不限域名，空则仅限 url 所在域名）
    QString userAgent;           // 可选："mobile" | "desktop" | 自定义 UA
};

struct Tile
{
    QString type;        // acme.gauge
    QString legacyType;  // 旧自定义控件转换来的：原来的 custom:<id>，布局里存的是它
    QString title;
    QString category;
    QString entry;
    QString html;        // 旧控件转换来的内嵌网页(没有文件)
    QSize defaultSize{60, 36};  // 格：240 列，一行 5 像素
    QSize minSize{24, 16};
    // 取代的旧自定义控件 ID(用户自己导入的同一个控件的旧版)：加载时删掉旧控件，工作台上放着的旧控件改用这个
    QStringList replaces;
};

// 通道 / 输出：manifest 里写 "转速[rpm]" 或 {"name": "转速", "unit": "rpm"}；function 的输出还可以写 key
struct ChannelSpec
{
    QString key;  // function 的输出：tick 返回对象的键(不写跟 name 一样)
    QString name;
    QString unit;
};

// 协议：parser 是一个 JS 文件，写法跟自定义协议的「脚本」格式一样(定义 parse(bytes))，
// 在「协议」下拉框里出现，跟自定义协议一样解析(独立的引擎，只有取数、校验这些小函数，不需要权限)
struct Protocol
{
    QString id;
    QString title;
    QString parser;  // JS 文件
    QList<ChannelSpec> channels;  // parse 返回 values 时各通道的名字、单位(可以不写)
};

// 流程步骤的一个参数(步骤编辑窗口里的一项)
struct StepParam
{
    QString name;   // 传给 run(args) 的键
    QString title;  // 编辑窗口里显示的名字(不写用 name)
    QString type = QStringLiteral("string");  // string | number | boolean | enum
    QJsonValue defaultValue;
    QStringList enumValues;
    QString description;
};

// 流程步骤：handler 是一个 JS 文件(CommonJS)，导出 run(args, ctx)，在扩展自己的引擎里运行(能用 velix.*)
struct FlowStep
{
    QString type;
    QString title;
    QString handler;  // JS 文件
    QString description;
    QList<StepParam> params;
};

// 流程运行到扩展步骤时的一次调用：流程引擎填前四项，扩展宿主运行 run(args, ctx) 后填后面的
struct StepCall
{
    QString step;          // acme.readReg
    QVariantMap args;      // 参数，${变量} 已经换成值(文字)；宿主按声明的类型转成数字、true / false
    QHash<QString, QString> vars;  // 运行中变量现在的值(ctx.vars)
    QString line;          // 最近等到的那一行(ctx.line)
    bool handled = false;  // 有扩展提供这个步骤
    bool ok = false;
    QString result;        // 返回值写成的文字(存进 saveAs)
    QHash<QString, QString> changedVars;  // ctx.vars 里改了的
    QStringList logs;      // ctx.log 写的
    QString error;
};

// function：script 是一个 function 脚本(定义 tick)，用户新建 function 时可以从这里选，代码复制进 function
struct Function
{
    QString id;
    QString title;
    QString script;  // JS 文件
    QString description;
    QList<ChannelSpec> outputs;  // 不写就是一个输出 value
};

struct Setting
{
    QString key;          // acme.slaveId
    QString type;         // string | number | boolean | enum
    QString title;
    QString description;
    QJsonValue defaultValue;
    QStringList enumValues;  // type 为 enum 时的可选值
};

struct StatusItem
{
    QString id;
    QString text;
    QString tooltip;
    QString command;  // 点击时执行的命令，可以不写
};

struct Keybinding
{
    QString command;
    QString key;  // Ctrl+Shift+R
    QString mac;  // macOS 上另写的，可以不写(不写时 Ctrl 当 ⌘)
};

struct Contributes
{
    QList<Command> commands;
    QList<SidebarView> sidebarViews;
    QList<Tile> tiles;
    QList<Protocol> protocols;
    QList<FlowStep> flowSteps;
    QList<Function> functions;
    QList<Setting> configuration;
    QList<StatusItem> statusBar;
    QList<Keybinding> keybindings;

    bool isEmpty() const;
};

struct Manifest
{
    QString id;           // acme.modbus-tools
    QString name;
    QString version;      // 1.2.0
    QString publisher;    // acme(就是 ID 的前半段)
    QString description;
    QString engine;       // 适用的软件版本：">=0.11"、"^0.11"、"*"；空 = 不限
    QString main;         // 扩展宿主运行的 JS 入口，可以不写
    QStringList activationEvents;
    QStringList permissions;
    Contributes contributes;

    QString dirPath;      // 扩展所在的文件夹；旧格式转换来的为空
    QString legacySource; // 旧格式转换来的："appPlugin" | "tileExtension"；空 = 正常的扩展包

    // 读清单。dirPath 不空时还检查引用的文件都在。有错返回 false，errors 每条一个问题(写明位置)
    static bool parse(const QJsonObject &json, const QString &dirPath, Manifest *out, QStringList *errors);
    // 读一个扩展文件夹(里面的 manifest.json)
    static bool load(const QString &dirPath, Manifest *out, QStringList *errors);
    QJsonObject toJson() const;

    // 这个扩展能不能在 appVersion(如 "0.11.0"、"v0.11.0")上用
    bool isCompatibleWith(const QString &appVersion) const;

    // 旧格式转换：侧边栏应用插件 → 一个侧边栏面板；自定义控件 → 一个工作台控件
    static Manifest fromAppPlugin(const AppPlugin &plugin);
    static Manifest fromTileExtension(const TileExtension &tile);
};

// 反过来：扩展的侧边栏面板 / 工作台控件交给现有的网页宿主显示(AppPluginHostWidget、CustomTile)。
// 面板 ID、控件类型就是转换后的插件 ID、控件 ID(acme.panel → 控件类型 custom:acme.panel)；
// 页面拿到的权限是扩展申请的权限里该宿主认识的那些。旧格式转换来的扩展(legacySource 不空)不用转回去
AppPlugin toAppPlugin(const Manifest &manifest, const SidebarView &view);
TileExtension toTileExtension(const Manifest &manifest, const Tile &tile);
// 协议 → 自定义协议的脚本格式(名字是协议标题)；function → 一个新 function 的定义(id 留空，加进去时再给)。
// 读不了 JS 文件时返回 false
bool toCustomProtocol(const Manifest &manifest, const Protocol &protocol, CustomProtocolDefinition *out,
                      QString *error = nullptr);
bool toFunctionDefinition(const Manifest &manifest, const Function &function, FunctionDefinition *out,
                          QString *error = nullptr);

// 权限：扩展要用哪些接口，安装时列给用户同意
QStringList knownPermissions();
QString permissionLabel(const QString &permission);
bool isDangerousPermission(const QString &permission);  // 能改设备状态或连网的

bool isValidExtensionId(const QString &id);
bool isSafeRelativePath(const QString &path);
// 版本号比较：a < b 返回负数，相等 0，a > b 正数(只比 主.次.修订，忽略 v 前缀和 -后缀)
int compareVersions(const QString &a, const QString &b);

// 加载到的全部扩展。同一个命令 / 面板 / 控件 / 协议 / 流程步骤 / function / 设置项 ID
// 只能有一个扩展提供：后加的冲突了就整个不收，记下原因
class Catalog
{
public:
    struct Problem
    {
        QString source;  // 扩展文件夹或扩展 ID
        QStringList errors;
    };

    // 加入一个扩展：ID 重复、跟已有扩展的贡献项撞名时不加，返回 false
    bool add(const Manifest &manifest, QStringList *errors = nullptr);
    // 扫描 rootDir 下的每个子文件夹(各有一个 manifest.json)；读不了的记进 problems()，不影响其他扩展
    int loadFolder(const QString &rootDir);
    void clear();

    const QList<Manifest> &extensions() const { return m_extensions; }
    const QList<Problem> &problems() const { return m_problems; }
    const Manifest *find(const QString &id) const;
    // 某个贡献项属于哪个扩展(命令、面板、控件类型、协议、流程步骤、function、设置项的 ID)
    const Manifest *ownerOf(const QString &contributionId) const;

private:
    QList<Manifest> m_extensions;
    QList<Problem> m_problems;
};

// ---------------- 统一扩展打包、安装、启停与旧版插件迁移 ----------------

struct CatalogItem
{
    Manifest manifest;
    QMap<QString, QByteArray> files;
    QString category;
    QString downloadUrl;
    QString sha256;
};

bool isBuiltIn(const Manifest &manifest);
QJsonObject exportPackageToJson(const Manifest &manifest, QString *error = nullptr);
bool exportPackage(const Manifest &manifest, const QString &filePath, QString *error = nullptr);
// 同时兼容新版 v2（#9 统一扩展 .vxext）与旧版 v1（AppPlugin .vxext）
bool parsePackageJson(const QJsonObject &pkg,
                      Manifest *outManifest,
                      QMap<QString, QByteArray> *outFiles = nullptr,
                      QString *error = nullptr);
bool parsePackage(const QString &filePath,
                  Manifest *outManifest,
                  QMap<QString, QByteArray> *outFiles = nullptr,
                  QString *error = nullptr);
bool installPackage(const QString &extensionsRoot,
                    const Manifest &manifest,
                    const QMap<QString, QByteArray> &files = {},
                    QString *error = nullptr);
bool installFromFolder(const QString &extensionsRoot,
                       const QString &sourceDir,
                       QString *installedId = nullptr,
                       QString *error = nullptr);
bool uninstall(const QString &extensionsRoot,
               const QString &extensionId,
               QString *error = nullptr);

QStringList disabledIds(const QString &settingsKey = QStringLiteral("extensions/disabled"));
bool isDisabled(const QString &extensionId, const QString &settingsKey = QStringLiteral("extensions/disabled"));
void setDisabled(const QString &extensionId,
                 bool disabled,
                 const QString &settingsKey = QStringLiteral("extensions/disabled"));

// 将旧版 AppPluginStore 中用户已安装的侧边栏插件一次性迁移至 extensionsRoot
QStringList migrateLegacyAppPlugins(AppPluginStore *legacyStore,
                                    const QString &extensionsRoot,
                                    const QString &disabledSettingsKey = QStringLiteral("extensions/disabled"));
// 内置精选调试工具（以标准 #9 扩展条目形式提供给统一扩展市场）
QList<CatalogItem> builtInMarketplaceItems();

// 后端扩展脚本 TypeScript 声明（velix-host.d.ts）与多文件起始扩展模板
QString hostTypeDefinitions();
bool ensureHostTypeDefinitionsInDir(const QString &dirPath, QString *error = nullptr);
bool createStarterExtension(const QString &targetDir,
                            const QString &id,
                            const QString &name,
                            QString *error = nullptr);

} // namespace Extension

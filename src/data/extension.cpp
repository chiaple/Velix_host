#include "data/extension.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include "comm/customprotocol.h"
#include "data/appplugin.h"
#include "data/functiondefinition.h"
#include "data/tileextension.h"

namespace Extension {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Extension", text);
}

constexpr int kGridColumns = 240;  // 工作台网格的列数

// 一条一条收集问题，带上出错的位置
class Checker
{
public:
    Checker(QStringList *errors, QString dirPath) : m_errors(errors), m_dir(std::move(dirPath)) {}

    void fail(const QString &where, const QString &message)
    {
        if (m_errors)
            m_errors->append(where.isEmpty() ? message : QStringLiteral("%1：%2").arg(where, message));
        m_ok = false;
    }
    bool ok() const { return m_ok; }

    QString text(const QJsonObject &obj, const QString &key, const QString &where, bool required)
    {
        const QJsonValue v = obj.value(key);
        if (v.isUndefined() || v.isNull()) {
            if (required)
                fail(where + QLatin1Char('.') + key, tr("不能为空"));
            return {};
        }
        if (!v.isString()) {
            fail(where + QLatin1Char('.') + key, tr("应为文本"));
            return {};
        }
        const QString s = v.toString().trimmed();
        if (required && s.isEmpty())
            fail(where + QLatin1Char('.') + key, tr("不能为空"));
        return s;
    }

    // 扩展包里的文件：只能是相对路径、不能用 .. 跳出扩展文件夹；知道文件夹时检查文件存在
    void file(const QString &path, const QString &where)
    {
        if (path.isEmpty())
            return;
        if (!isSafeRelativePath(path)) {
            fail(where, tr("应为扩展文件夹内的相对路径(不能是绝对路径，也不能包含 ..)：%1").arg(path));
            return;
        }
        if (!m_dir.isEmpty() && !QFileInfo::exists(QDir(m_dir).filePath(path)))
            fail(where, tr("找不到文件：%1").arg(path));
    }

    // 贡献项的 ID：以「发布者.」开头，扩展内不重复
    void contributionId(const QString &id, const QString &publisher, const QString &where, QSet<QString> *seen)
    {
        if (id.isEmpty())
            return;  // 已经报过「不能为空」
        static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*$"));
        if (!re.match(id).hasMatch()) {
            fail(where, tr("只能使用字母、数字、点、下划线和连字符：%1").arg(id));
            return;
        }
        if (!publisher.isEmpty() && !id.startsWith(publisher + QLatin1Char('.')))
            fail(where, tr("应以发布者「%1.」开头，避免与内置功能或其他扩展重名：%2").arg(publisher, id));
        if (seen->contains(id))
            fail(where, tr("重复：%1").arg(id));
        seen->insert(id);
    }

private:
    QStringList *m_errors;
    QString m_dir;
    bool m_ok = true;
};

QJsonArray arrayOf(const QJsonObject &obj, const QString &key, Checker &check, const QString &where)
{
    const QJsonValue v = obj.value(key);
    if (v.isUndefined())
        return {};
    if (!v.isArray()) {
        check.fail(where + QLatin1Char('.') + key, tr("应为数组"));
        return {};
    }
    return v.toArray();
}

QSize sizeOf(const QJsonValue &v, QSize fallback, Checker &check, const QString &where)
{
    if (v.isUndefined())
        return fallback;
    const QJsonArray a = v.toArray();
    if (!v.isArray() || a.size() != 2 || !a.at(0).isDouble() || !a.at(1).isDouble()) {
        check.fail(where, tr("应写成 [宽, 高](单位：格)"));
        return fallback;
    }
    const QSize size(a.at(0).toInt(), a.at(1).toInt());
    if (size.width() < 1 || size.height() < 1 || size.width() > kGridColumns)
        check.fail(where, tr("宽应在 1～%1 格之间，高至少 1 格").arg(kGridColumns));
    return size;
}

// "1.2.3" → {1, 2, 3}；忽略 v 前缀和 -后缀(1.2.3-beta)
QList<int> versionParts(QString v)
{
    v = v.trimmed();
    if (v.startsWith(QLatin1Char('v')) || v.startsWith(QLatin1Char('V')))
        v.remove(0, 1);
    v = v.section(QLatin1Char('-'), 0, 0).section(QLatin1Char('+'), 0, 0);
    QList<int> parts;
    for (const QString &p : v.split(QLatin1Char('.')))
        parts.append(p.toInt());
    while (parts.size() < 3)
        parts.append(0);
    return parts;
}

bool isValidVersion(const QString &v)
{
    static const QRegularExpression re(QStringLiteral("^\\d+\\.\\d+\\.\\d+(-[0-9A-Za-z.-]+)?$"));
    return re.match(v).hasMatch();
}

// 适用的软件版本："*"、"0.11"、">=0.11"、"^0.11.2"
bool isValidEngine(const QString &e)
{
    static const QRegularExpression re(QStringLiteral("^(\\*|(>=|\\^)?\\d+(\\.\\d+){0,2})$"));
    return e.isEmpty() || re.match(e).hasMatch();
}

const QStringList &activationPrefixes()
{
    static const QStringList prefixes = {
        QStringLiteral("onCommand:"),  QStringLiteral("onView:"),     QStringLiteral("onTile:"),
        QStringLiteral("onProtocol:"), QStringLiteral("onFlowStep:"), QStringLiteral("onFunction:"),
    };
    return prefixes;
}

} // namespace

bool Contributes::isEmpty() const
{
    return commands.isEmpty() && sidebarViews.isEmpty() && tiles.isEmpty() && protocols.isEmpty()
           && flowSteps.isEmpty() && functions.isEmpty() && configuration.isEmpty() && statusBar.isEmpty()
           && keybindings.isEmpty();
}

QStringList knownPermissions()
{
    return {
        QStringLiteral("channels:read"),     QStringLiteral("frames:read"),  QStringLiteral("terminal:read"),
        QStringLiteral("theme:read"),        QStringLiteral("storage"),      QStringLiteral("session:persist"),
        QStringLiteral("device:send"),       QStringLiteral("automation"),   QStringLiteral("timewindow:control"),
        QStringLiteral("network"),
    };
}

QString permissionLabel(const QString &permission)
{
    if (permission == QLatin1String("channels:read")) return tr("读取通道数据");
    if (permission == QLatin1String("frames:read")) return tr("读取协议帧");
    if (permission == QLatin1String("terminal:read")) return tr("读取终端内容");
    if (permission == QLatin1String("theme:read")) return tr("读取外观颜色");
    if (permission == QLatin1String("storage")) return tr("保存扩展自身的数据");
    if (permission == QLatin1String("session:persist")) return tr("保留网页登录状态");
    if (permission == QLatin1String("device:send")) return tr("向设备发送数据");
    if (permission == QLatin1String("automation")) return tr("运行和修改自动化流程");
    if (permission == QLatin1String("timewindow:control")) return tr("控制示波器的显示范围和暂停");
    if (permission == QLatin1String("network")) return tr("访问网络");
    return permission;
}

bool isDangerousPermission(const QString &permission)
{
    return permission == QLatin1String("device:send") || permission == QLatin1String("automation")
           || permission == QLatin1String("network");
}

bool isValidExtensionId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9_-]*\\.[a-z0-9][a-z0-9_-]*$"));
    return id.size() <= 128 && re.match(id).hasMatch();
}

bool isSafeRelativePath(const QString &path)
{
    if (path.isEmpty() || path.startsWith(QLatin1Char('/')) || path.startsWith(QLatin1Char('\\'))
        || QDir::isAbsolutePath(path) || path.contains(QLatin1Char(':')))
        return false;
    const QStringList parts = QString(path).replace(QLatin1Char('\\'), QLatin1Char('/')).split(QLatin1Char('/'));
    return !parts.contains(QStringLiteral(".."));
}

int compareVersions(const QString &a, const QString &b)
{
    const QList<int> pa = versionParts(a), pb = versionParts(b);
    for (int i = 0; i < 3; ++i)
        if (pa.at(i) != pb.at(i))
            return pa.at(i) < pb.at(i) ? -1 : 1;
    return 0;
}

bool Manifest::parse(const QJsonObject &json, const QString &dirPath, Manifest *out, QStringList *errors)
{
    Checker check(errors, dirPath);
    Manifest m;
    m.dirPath = dirPath;

    m.id = check.text(json, QStringLiteral("id"), QString(), true);
    if (!m.id.isEmpty() && !isValidExtensionId(m.id))
        check.fail(QStringLiteral("id"), tr("应写成「发布者.名称」，只用小写字母、数字、下划线和连字符，例如 acme.modbus-tools：%1").arg(m.id));
    m.publisher = m.id.section(QLatin1Char('.'), 0, 0);
    const QString publisher = check.text(json, QStringLiteral("publisher"), QString(), false);
    if (!publisher.isEmpty() && publisher != m.publisher)
        check.fail(QStringLiteral("publisher"), tr("应与 ID 的前半段「%1」一致").arg(m.publisher));

    m.name = check.text(json, QStringLiteral("name"), QString(), true);
    m.version = check.text(json, QStringLiteral("version"), QString(), true);
    if (!m.version.isEmpty() && !isValidVersion(m.version))
        check.fail(QStringLiteral("version"), tr("应写成「主.次.修订」，例如 1.2.0：%1").arg(m.version));
    m.description = check.text(json, QStringLiteral("description"), QString(), false);
    m.engine = json.value(QStringLiteral("engines")).toObject().value(QStringLiteral("velix")).toString().trimmed();
    if (!isValidEngine(m.engine))
        check.fail(QStringLiteral("engines.velix"), tr("应写成 *、0.11、>=0.11 或 ^0.11：%1").arg(m.engine));
    m.main = check.text(json, QStringLiteral("main"), QString(), false);
    check.file(m.main, QStringLiteral("main"));

    for (const QJsonValue &v : arrayOf(json, QStringLiteral("permissions"), check, QString())) {
        const QString p = v.toString().trimmed();
        if (!knownPermissions().contains(p))
            check.fail(QStringLiteral("permissions"), tr("不认识的权限：%1").arg(v.toString()));
        else if (!m.permissions.contains(p))
            m.permissions.append(p);
    }

    // ---- contributes ----
    const QJsonObject c = json.value(QStringLiteral("contributes")).toObject();
    if (json.contains(QStringLiteral("contributes")) && !json.value(QStringLiteral("contributes")).isObject())
        check.fail(QStringLiteral("contributes"), tr("应为对象"));
    QSet<QString> ids;  // 扩展内所有贡献项 ID 不重复
    const QString cw = QStringLiteral("contributes");
    auto at = [&cw](const QString &key, int i) { return QStringLiteral("%1.%2[%3]").arg(cw, key).arg(i); };

    QJsonArray arr = arrayOf(c, QStringLiteral("commands"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        Command item;
        item.command = check.text(o, QStringLiteral("command"), at(QStringLiteral("commands"), i), true);
        item.title = check.text(o, QStringLiteral("title"), at(QStringLiteral("commands"), i), true);
        item.category = check.text(o, QStringLiteral("category"), at(QStringLiteral("commands"), i), false);
        check.contributionId(item.command, m.publisher, at(QStringLiteral("commands"), i) + QStringLiteral(".command"), &ids);
        m.contributes.commands.append(item);
    }
    if (!m.contributes.commands.isEmpty() && m.main.isEmpty())
        check.fail(QStringLiteral("main"), tr("提供命令时须指定实现命令的 main 脚本"));

    arr = arrayOf(c, QStringLiteral("sidebarViews"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        const QString w = at(QStringLiteral("sidebarViews"), i);
        SidebarView item;
        item.id = check.text(o, QStringLiteral("id"), w, true);
        item.title = check.text(o, QStringLiteral("title"), w, true);
        item.icon = check.text(o, QStringLiteral("icon"), w, false);
        item.entry = check.text(o, QStringLiteral("entry"), w, false);
        item.url = check.text(o, QStringLiteral("url"), w, false);
        check.contributionId(item.id, m.publisher, w + QStringLiteral(".id"), &ids);
        if (item.entry.isEmpty() == item.url.isEmpty())
            check.fail(w, tr("entry(本地网页)与 url(网页地址)须填写其中一项"));
        check.file(item.entry, w + QStringLiteral(".entry"));
        if (!item.icon.isEmpty() && item.icon.contains(QLatin1Char('.')))
            check.file(item.icon, w + QStringLiteral(".icon"));
        if (!item.url.isEmpty()) {
            const QUrl url(item.url);
            if (!url.isValid() || (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")))
                check.fail(w + QStringLiteral(".url"), tr("应为 http / https 地址：%1").arg(item.url));
            if (!m.permissions.contains(QStringLiteral("network")))
                check.fail(w + QStringLiteral(".url"), tr("打开网页须申请 network 权限"));
        }
        m.contributes.sidebarViews.append(item);
    }

    arr = arrayOf(c, QStringLiteral("tiles"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        const QString w = at(QStringLiteral("tiles"), i);
        Tile item;
        item.type = check.text(o, QStringLiteral("type"), w, true);
        item.title = check.text(o, QStringLiteral("title"), w, true);
        item.category = check.text(o, QStringLiteral("category"), w, false);
        item.entry = check.text(o, QStringLiteral("entry"), w, true);
        check.contributionId(item.type, m.publisher, w + QStringLiteral(".type"), &ids);
        check.file(item.entry, w + QStringLiteral(".entry"));
        item.minSize = sizeOf(o.value(QStringLiteral("minSize")), item.minSize, check, w + QStringLiteral(".minSize"));
        item.defaultSize = sizeOf(o.value(QStringLiteral("defaultSize")), item.defaultSize, check, w + QStringLiteral(".defaultSize"));
        if (item.defaultSize.width() < item.minSize.width() || item.defaultSize.height() < item.minSize.height())
            check.fail(w + QStringLiteral(".defaultSize"), tr("不能小于 minSize"));
        m.contributes.tiles.append(item);
    }

    // protocols / flowSteps / functions：ID、标题、一个 JS 文件，再加各自的附加项
    auto scripted = [&](const QString &key, const QString &idKey, const QString &fileKey, auto extra) {
        const QJsonArray a = arrayOf(c, key, check, cw);
        for (int i = 0; i < a.size(); ++i) {
            const QJsonObject o = a.at(i).toObject();
            const QString w = at(key, i);
            const QString id = check.text(o, idKey, w, true);
            const QString title = check.text(o, QStringLiteral("title"), w, true);
            const QString file = check.text(o, fileKey, w, true);
            check.contributionId(id, m.publisher, w + QLatin1Char('.') + idKey, &ids);
            check.file(file, w + QLatin1Char('.') + fileKey);
            extra(o, w, id, title, file);
        }
    };
    // "转速[rpm]" 或 {"name": "转速", "unit": "rpm", "key": "speed"}
    auto channelList = [&](const QJsonObject &o, const QString &key, const QString &w, bool withKey) {
        QList<ChannelSpec> list;
        const QJsonArray a = arrayOf(o, key, check, w);
        static const QRegularExpression unitRe(QStringLiteral("^(.*?)\\s*\\[([^\\]]*)\\]$"));
        QSet<QString> seen;
        for (int i = 0; i < a.size(); ++i) {
            const QString where = QStringLiteral("%1.%2[%3]").arg(w, key).arg(i);
            ChannelSpec spec;
            if (a.at(i).isString()) {
                const QString text = a.at(i).toString().trimmed();
                const QRegularExpressionMatch match = unitRe.match(text);
                spec.name = match.hasMatch() ? match.captured(1).trimmed() : text;
                spec.unit = match.hasMatch() ? match.captured(2).trimmed() : QString();
            } else if (a.at(i).isObject()) {
                const QJsonObject item = a.at(i).toObject();
                spec.name = check.text(item, QStringLiteral("name"), where, true);
                spec.unit = check.text(item, QStringLiteral("unit"), where, false);
                if (withKey)
                    spec.key = check.text(item, QStringLiteral("key"), where, false);
            } else {
                check.fail(where, tr("应写成「名称[单位]」或 {\"name\": …, \"unit\": …}"));
                continue;
            }
            if (spec.name.isEmpty()) {
                check.fail(where, tr("名称不能为空"));
                continue;
            }
            if (spec.key.isEmpty())
                spec.key = spec.name;
            if (seen.contains(spec.key))
                check.fail(where, tr("重复：%1").arg(spec.key));
            seen.insert(spec.key);
            list.append(spec);
        }
        return list;
    };
    scripted(QStringLiteral("protocols"), QStringLiteral("id"), QStringLiteral("parser"),
             [&](const QJsonObject &o, const QString &w, const QString &id, const QString &title, const QString &file) {
                 Protocol item{id, title, file, {}};
                 item.channels = channelList(o, QStringLiteral("channels"), w, false);
                 m.contributes.protocols.append(item);
             });
    scripted(QStringLiteral("flowSteps"), QStringLiteral("type"), QStringLiteral("handler"),
             [&](const QJsonObject &o, const QString &w, const QString &id, const QString &title, const QString &file) {
                 FlowStep item;
                 item.type = id;
                 item.title = title;
                 item.handler = file;
                 item.description = check.text(o, QStringLiteral("description"), w, false);
                 const QJsonArray params = arrayOf(o, QStringLiteral("params"), check, w);
                 QSet<QString> names;
                 static const QRegularExpression nameRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
                 for (int i = 0; i < params.size(); ++i) {
                     const QString pw = QStringLiteral("%1.params[%2]").arg(w).arg(i);
                     const QJsonObject po = params.at(i).toObject();
                     StepParam param;
                     param.name = check.text(po, QStringLiteral("name"), pw, true);
                     param.title = check.text(po, QStringLiteral("title"), pw, false);
                     param.description = check.text(po, QStringLiteral("description"), pw, false);
                     const QString type = check.text(po, QStringLiteral("type"), pw, false);
                     if (!type.isEmpty())
                         param.type = type;
                     if (!param.name.isEmpty() && !nameRe.match(param.name).hasMatch())
                         check.fail(pw + QStringLiteral(".name"), tr("只能使用字母、数字和下划线，且不能以数字开头：%1").arg(param.name));
                     if (names.contains(param.name))
                         check.fail(pw + QStringLiteral(".name"), tr("重复：%1").arg(param.name));
                     names.insert(param.name);
                     static const QStringList types{QStringLiteral("string"), QStringLiteral("number"),
                                                    QStringLiteral("boolean"), QStringLiteral("enum")};
                     if (!types.contains(param.type))
                         check.fail(pw + QStringLiteral(".type"), tr("应为 string、number、boolean 或 enum：%1").arg(param.type));
                     for (const QJsonValue &v : arrayOf(po, QStringLiteral("enum"), check, pw))
                         param.enumValues.append(v.toVariant().toString());
                     if (param.type == QLatin1String("enum") && param.enumValues.isEmpty())
                         check.fail(pw + QStringLiteral(".enum"), tr("enum 类型需要列出可选值"));
                     param.defaultValue = po.value(QStringLiteral("default"));
                     item.params.append(param);
                 }
                 m.contributes.flowSteps.append(item);
             });
    scripted(QStringLiteral("functions"), QStringLiteral("id"), QStringLiteral("script"),
             [&](const QJsonObject &o, const QString &w, const QString &id, const QString &title, const QString &file) {
                 Function item;
                 item.id = id;
                 item.title = title;
                 item.script = file;
                 item.description = check.text(o, QStringLiteral("description"), w, false);
                 item.outputs = channelList(o, QStringLiteral("outputs"), w, true);
                 m.contributes.functions.append(item);
             });

    arr = arrayOf(c, QStringLiteral("configuration"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        const QString w = at(QStringLiteral("configuration"), i);
        Setting item;
        item.key = check.text(o, QStringLiteral("key"), w, true);
        item.type = check.text(o, QStringLiteral("type"), w, true);
        item.title = check.text(o, QStringLiteral("title"), w, true);
        item.description = check.text(o, QStringLiteral("description"), w, false);
        item.defaultValue = o.value(QStringLiteral("default"));
        for (const QJsonValue &v : o.value(QStringLiteral("enum")).toArray())
            item.enumValues.append(v.toString());
        check.contributionId(item.key, m.publisher, w + QStringLiteral(".key"), &ids);
        const QJsonValue d = item.defaultValue;
        if (item.type == QLatin1String("string")) {
            if (!d.isUndefined() && !d.isString())
                check.fail(w + QStringLiteral(".default"), tr("类型为 string，默认值应为文本"));
        } else if (item.type == QLatin1String("number")) {
            if (!d.isUndefined() && !d.isDouble())
                check.fail(w + QStringLiteral(".default"), tr("类型为 number，默认值应为数字"));
        } else if (item.type == QLatin1String("boolean")) {
            if (!d.isUndefined() && !d.isBool())
                check.fail(w + QStringLiteral(".default"), tr("类型为 boolean，默认值应为 true 或 false"));
        } else if (item.type == QLatin1String("enum")) {
            if (item.enumValues.isEmpty())
                check.fail(w + QStringLiteral(".enum"), tr("类型为 enum 时须列出可选值"));
            else if (!d.isUndefined() && !item.enumValues.contains(d.toString()))
                check.fail(w + QStringLiteral(".default"), tr("默认值应为可选值之一"));
        } else if (!item.type.isEmpty()) {
            check.fail(w + QStringLiteral(".type"), tr("应为 string、number、boolean 或 enum：%1").arg(item.type));
        }
        m.contributes.configuration.append(item);
    }

    QSet<QString> commandIds;
    for (const Command &cmd : std::as_const(m.contributes.commands))
        commandIds.insert(cmd.command);

    arr = arrayOf(c, QStringLiteral("statusBar"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        const QString w = at(QStringLiteral("statusBar"), i);
        StatusItem item;
        item.id = check.text(o, QStringLiteral("id"), w, true);
        item.text = check.text(o, QStringLiteral("text"), w, true);
        item.tooltip = check.text(o, QStringLiteral("tooltip"), w, false);
        item.command = check.text(o, QStringLiteral("command"), w, false);
        check.contributionId(item.id, m.publisher, w + QStringLiteral(".id"), &ids);
        if (!item.command.isEmpty() && !commandIds.contains(item.command))
            check.fail(w + QStringLiteral(".command"), tr("须在 contributes.commands 中声明：%1").arg(item.command));
        m.contributes.statusBar.append(item);
    }

    arr = arrayOf(c, QStringLiteral("keybindings"), check, cw);
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        const QString w = at(QStringLiteral("keybindings"), i);
        Keybinding item;
        item.command = check.text(o, QStringLiteral("command"), w, true);
        item.key = check.text(o, QStringLiteral("key"), w, true);
        item.mac = check.text(o, QStringLiteral("mac"), w, false);
        if (!item.command.isEmpty() && !commandIds.contains(item.command))
            check.fail(w + QStringLiteral(".command"), tr("须在 contributes.commands 中声明：%1").arg(item.command));
        for (const QString &key : {item.key, item.mac}) {
            if (key.isEmpty())
                continue;
            const QKeySequence seq = QKeySequence::fromString(key, QKeySequence::PortableText);
            if (seq.isEmpty() || seq.toString(QKeySequence::PortableText).compare(key, Qt::CaseInsensitive) != 0)
                check.fail(w, tr("快捷键格式不正确，应为 Ctrl+Shift+R 这类写法：%1").arg(key));
        }
        m.contributes.keybindings.append(item);
    }

    // ---- 启动时机：引用的命令 / 面板 / 控件……要在 contributes 里 ----
    for (const QJsonValue &v : arrayOf(json, QStringLiteral("activationEvents"), check, QString())) {
        const QString e = v.toString().trimmed();
        if (e == QLatin1String("*") || e == QLatin1String("onStartup")) {
            m.activationEvents.append(e);
            continue;
        }
        bool known = false;
        for (const QString &prefix : activationPrefixes()) {
            if (!e.startsWith(prefix))
                continue;
            known = true;
            const QString target = e.mid(prefix.size());
            if (!ids.contains(target))
                check.fail(QStringLiteral("activationEvents"), tr("「%1」引用的 %2 未在 contributes 中声明").arg(e, target));
        }
        if (!known)
            check.fail(QStringLiteral("activationEvents"),
                       tr("不认识的启动时机：%1(可用 onStartup、onCommand:、onView:、onTile:、onProtocol:、onFlowStep:、onFunction:)").arg(e));
        m.activationEvents.append(e);
    }

    if (!check.ok())
        return false;
    if (out)
        *out = m;
    return true;
}

bool Manifest::load(const QString &dirPath, Manifest *out, QStringList *errors)
{
    QFile file(QDir(dirPath).filePath(QStringLiteral("manifest.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        if (errors)
            errors->append(tr("无法打开 manifest.json：%1").arg(file.errorString()));
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errors)
            errors->append(tr("manifest.json 不是有效的 JSON 对象：%1(位置 %2)")
                               .arg(parseError.errorString()).arg(parseError.offset));
        return false;
    }
    return parse(doc.object(), dirPath, out, errors);
}

QJsonObject Manifest::toJson() const
{
    QJsonObject json{{"id", id}, {"name", name}, {"version", version}, {"publisher", publisher}};
    if (!description.isEmpty()) json.insert("description", description);
    if (!engine.isEmpty()) json.insert("engines", QJsonObject{{"velix", engine}});
    if (!main.isEmpty()) json.insert("main", main);
    if (!activationEvents.isEmpty()) json.insert("activationEvents", QJsonArray::fromStringList(activationEvents));
    if (!permissions.isEmpty()) json.insert("permissions", QJsonArray::fromStringList(permissions));

    auto put = [](QJsonObject &o, const char *key, const QString &value) {
        if (!value.isEmpty())
            o.insert(QLatin1String(key), value);
    };
    auto size = [](QSize s) { return QJsonArray{s.width(), s.height()}; };
    QJsonObject c;
    QJsonArray a;
    for (const Command &x : contributes.commands) {
        QJsonObject o{{"command", x.command}, {"title", x.title}};
        put(o, "category", x.category);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("commands", a);
    a = {};
    for (const SidebarView &x : contributes.sidebarViews) {
        QJsonObject o{{"id", x.id}, {"title", x.title}};
        put(o, "icon", x.icon);
        put(o, "entry", x.entry);
        put(o, "url", x.url);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("sidebarViews", a);
    a = {};
    for (const Tile &x : contributes.tiles) {
        QJsonObject o{{"type", x.type}, {"title", x.title}, {"defaultSize", size(x.defaultSize)}, {"minSize", size(x.minSize)}};
        put(o, "category", x.category);
        put(o, "entry", x.entry);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("tiles", a);
    a = {};
    auto channelsJson = [](const QList<ChannelSpec> &list, bool withKey) {
        QJsonArray out;
        for (const ChannelSpec &spec : list) {
            QJsonObject o{{"name", spec.name}};
            if (!spec.unit.isEmpty()) o.insert("unit", spec.unit);
            if (withKey && spec.key != spec.name) o.insert("key", spec.key);
            out.append(o);
        }
        return out;
    };
    for (const Protocol &x : contributes.protocols) {
        QJsonObject o{{"id", x.id}, {"title", x.title}, {"parser", x.parser}};
        if (!x.channels.isEmpty()) o.insert("channels", channelsJson(x.channels, false));
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("protocols", a);
    a = {};
    for (const FlowStep &x : contributes.flowSteps) {
        QJsonObject o{{"type", x.type}, {"title", x.title}, {"handler", x.handler}};
        put(o, "description", x.description);
        QJsonArray params;
        for (const StepParam &p : x.params) {
            QJsonObject po{{"name", p.name}, {"type", p.type}};
            put(po, "title", p.title);
            put(po, "description", p.description);
            if (!p.defaultValue.isUndefined()) po.insert("default", p.defaultValue);
            if (!p.enumValues.isEmpty()) po.insert("enum", QJsonArray::fromStringList(p.enumValues));
            params.append(po);
        }
        if (!params.isEmpty()) o.insert("params", params);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("flowSteps", a);
    a = {};
    for (const Function &x : contributes.functions) {
        QJsonObject o{{"id", x.id}, {"title", x.title}, {"script", x.script}};
        put(o, "description", x.description);
        if (!x.outputs.isEmpty()) o.insert("outputs", channelsJson(x.outputs, true));
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("functions", a);
    a = {};
    for (const Setting &x : contributes.configuration) {
        QJsonObject o{{"key", x.key}, {"type", x.type}, {"title", x.title}};
        put(o, "description", x.description);
        if (!x.defaultValue.isUndefined()) o.insert("default", x.defaultValue);
        if (!x.enumValues.isEmpty()) o.insert("enum", QJsonArray::fromStringList(x.enumValues));
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("configuration", a);
    a = {};
    for (const StatusItem &x : contributes.statusBar) {
        QJsonObject o{{"id", x.id}, {"text", x.text}};
        put(o, "tooltip", x.tooltip);
        put(o, "command", x.command);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("statusBar", a);
    a = {};
    for (const Keybinding &x : contributes.keybindings) {
        QJsonObject o{{"command", x.command}, {"key", x.key}};
        put(o, "mac", x.mac);
        a.append(o);
    }
    if (!a.isEmpty()) c.insert("keybindings", a);
    if (!c.isEmpty()) json.insert("contributes", c);
    return json;
}

bool Manifest::isCompatibleWith(const QString &appVersion) const
{
    const QString e = engine.trimmed();
    if (e.isEmpty() || e == QLatin1String("*"))
        return true;
    if (e.startsWith(QLatin1String(">=")))
        return compareVersions(appVersion, e.mid(2)) >= 0;
    if (e.startsWith(QLatin1Char('^'))) {
        // ^0.11.2：0.11.2 及以上、主版本不变；主版本是 0 时次版本也不变(0.x 视为不稳定)
        const QString base = e.mid(1);
        const QList<int> want = versionParts(base), have = versionParts(appVersion);
        if (compareVersions(appVersion, base) < 0 || have.at(0) != want.at(0))
            return false;
        return want.at(0) != 0 || have.at(1) == want.at(1);
    }
    return compareVersions(appVersion, e) == 0;
}

Manifest Manifest::fromAppPlugin(const AppPlugin &plugin)
{
    Manifest m;
    // 内置推荐的归在 velix 发布者下，用户自己装的归在 local 下
    m.publisher = plugin.builtInCatalog ? QStringLiteral("velix") : QStringLiteral("local");
    m.id = m.publisher + QLatin1Char('.') + plugin.id;
    m.name = plugin.name;
    m.version = isValidVersion(plugin.version) ? plugin.version : QStringLiteral("1.0.0");
    m.description = plugin.description;
    m.permissions = plugin.permissions;
    m.dirPath = plugin.dirPath;
    m.legacySource = QStringLiteral("appPlugin");
    SidebarView view;
    view.id = m.id;
    view.title = plugin.shortTitle.isEmpty() ? plugin.name : plugin.shortTitle;
    view.icon = plugin.iconGlyph;
    if (plugin.isWebApp())
        view.url = plugin.url;
    else if (!plugin.html.isEmpty())
        view.html = plugin.html;
    else
        view.entry = plugin.entry;
    m.contributes.sidebarViews.append(view);
    m.activationEvents.append(QStringLiteral("onView:") + view.id);
    return m;
}

AppPlugin toAppPlugin(const Manifest &manifest, const SidebarView &view)
{
    AppPlugin plugin;
    plugin.id = view.id;
    plugin.name = manifest.name;
    plugin.shortTitle = view.title;
    plugin.version = manifest.version;
    plugin.author = manifest.publisher;
    plugin.description = manifest.description;
    plugin.category = QStringLiteral("扩展");
    // 图标：一两个字符的(表情、符号)直接当标签图标；图标文件第 6 阶段再支持
    if (!view.icon.isEmpty() && view.icon.size() <= 2)
        plugin.iconGlyph = view.icon;
    plugin.dirPath = manifest.dirPath;
    plugin.permissions.clear();  // AppPlugin 默认带 network、session:persist：只给扩展申请了的
    for (const QString &permission : manifest.permissions) {
        if (AppPlugin::allPermissions().contains(permission))
            plugin.permissions.append(permission);
    }
    plugin.permissions.removeDuplicates();
    if (!view.url.isEmpty()) {
        plugin.kind = QStringLiteral("web_app");
        plugin.url = view.url;
        plugin.showNavBar = true;
        const QString host = QUrl(view.url).host();
        if (!host.isEmpty())
            plugin.allowedDomains = {host};
        // 网页面板一定要能连网才能打开(申请了 network 才会被加载，见主窗口的权限确认)
    } else {
        plugin.kind = QStringLiteral("local_app");
        plugin.showNavBar = false;
        plugin.entry = view.entry.isEmpty() ? QStringLiteral("index.html") : view.entry;
        plugin.html = view.html;
        if (plugin.html.isEmpty() && !manifest.dirPath.isEmpty()) {
            QFile file(QDir(manifest.dirPath).filePath(plugin.entry));
            if (file.open(QIODevice::ReadOnly))
                plugin.html = QString::fromUtf8(file.readAll());
        }
    }
    plugin.persistentSession = manifest.permissions.contains(QStringLiteral("session:persist"));
    plugin.enabled = true;
    return plugin;
}

TileExtension toTileExtension(const Manifest &manifest, const Tile &tile)
{
    TileExtension ext;
    ext.id = tile.type;
    ext.name = tile.title;
    ext.version = manifest.version;
    ext.author = manifest.publisher;
    ext.category = tile.category.isEmpty() ? manifest.name : tile.category;
    ext.description = manifest.description;
    ext.entry = tile.entry.isEmpty() ? QStringLiteral("index.html") : tile.entry;
    ext.html = tile.html;
    ext.dirPath = tile.html.isEmpty() ? manifest.dirPath : QString();
    ext.defaultSize = tile.defaultSize;
    ext.minSize = tile.minSize;
    ext.permissions.clear();
    for (const QString &permission : manifest.permissions) {
        if (TileExtension::allPermissions().contains(permission))
            ext.permissions.append(permission);
    }
    ext.permissions.removeDuplicates();
    return ext;
}

namespace {
bool readScript(const Manifest &manifest, const QString &file, QString *code, QString *error)
{
    QFile f(QDir(manifest.dirPath).filePath(file));
    if (manifest.dirPath.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("扩展「%1」：无法读取 %2").arg(manifest.name, file);
        return false;
    }
    *code = QString::fromUtf8(f.readAll());
    return true;
}
} // namespace

bool toCustomProtocol(const Manifest &manifest, const Protocol &protocol, CustomProtocolDefinition *out,
                      QString *error)
{
    CustomProtocolDefinition definition;
    definition.name = protocol.title;
    definition.format = CustomFormat::Script;
    definition.notes = manifest.name;
    for (const ChannelSpec &channel : protocol.channels)
        definition.scriptChannels.append({channel.name, channel.unit});
    if (!readScript(manifest, protocol.parser, &definition.script, error))
        return false;
    *out = definition;
    return true;
}

bool toFunctionDefinition(const Manifest &manifest, const Function &function, FunctionDefinition *out,
                          QString *error)
{
    FunctionDefinition definition;
    definition.name = function.title;
    for (const ChannelSpec &spec : function.outputs) {
        FunctionOutput output;
        output.key = spec.key;
        output.name = spec.name;
        output.unit = spec.unit;
        definition.outputs.append(output);
    }
    if (definition.outputs.isEmpty()) {
        FunctionOutput output;
        output.key = QStringLiteral("value");
        output.name = function.title;
        definition.outputs.append(output);
    }
    if (!readScript(manifest, function.script, &definition.code, error))
        return false;
    *out = definition;
    return true;
}

Manifest Manifest::fromTileExtension(const TileExtension &tile)
{
    Manifest m;
    m.publisher = QStringLiteral("local");
    m.id = m.publisher + QLatin1Char('.') + tile.id;
    m.name = tile.name;
    m.version = isValidVersion(tile.version) ? tile.version : QStringLiteral("1.0.0");
    m.description = tile.description;
    m.permissions = tile.permissions;
    m.dirPath = tile.dirPath;
    m.legacySource = QStringLiteral("tileExtension");
    Tile t;
    t.type = m.id;
    t.legacyType = QStringLiteral("custom:") + tile.id;  // 布局里存的还是它，用户的布局照样能打开
    t.title = tile.name;
    t.category = tile.category;
    if (!tile.html.isEmpty())
        t.html = tile.html;
    else
        t.entry = tile.entry;
    t.defaultSize = tile.defaultSize;
    t.minSize = tile.minSize;
    m.contributes.tiles.append(t);
    m.activationEvents.append(QStringLiteral("onTile:") + t.type);
    return m;
}

// ---------------- Catalog ----------------

namespace {

QStringList contributionIds(const Manifest &m)
{
    QStringList ids;
    for (const Command &x : m.contributes.commands) ids.append(x.command);
    for (const SidebarView &x : m.contributes.sidebarViews) ids.append(x.id);
    for (const Tile &x : m.contributes.tiles) {
        ids.append(x.type);
        if (!x.legacyType.isEmpty()) ids.append(x.legacyType);
    }
    for (const Protocol &x : m.contributes.protocols) ids.append(x.id);
    for (const FlowStep &x : m.contributes.flowSteps) ids.append(x.type);
    for (const Function &x : m.contributes.functions) ids.append(x.id);
    for (const Setting &x : m.contributes.configuration) ids.append(x.key);
    for (const StatusItem &x : m.contributes.statusBar) ids.append(x.id);
    return ids;
}

} // namespace

bool Catalog::add(const Manifest &manifest, QStringList *errors)
{
    QStringList problems;
    if (find(manifest.id))
        problems.append(tr("扩展 %1 已加载").arg(manifest.id));
    const QStringList ids = contributionIds(manifest);
    for (const QString &id : ids) {
        if (const Manifest *owner = ownerOf(id); owner && owner->id != manifest.id)
            problems.append(tr("%1 已由扩展 %2 提供").arg(id, owner->id));
    }
    if (!problems.isEmpty()) {
        if (errors)
            errors->append(problems);
        return false;
    }
    m_extensions.append(manifest);
    return true;
}

int Catalog::loadFolder(const QString &rootDir)
{
    int added = 0;
    const QDir root(rootDir);
    for (const QFileInfo &info : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        Manifest m;
        QStringList errors;
        if (Manifest::load(info.absoluteFilePath(), &m, &errors) && add(m, &errors))
            ++added;
        else
            m_problems.append({info.absoluteFilePath(), errors});
    }
    return added;
}

void Catalog::clear()
{
    m_extensions.clear();
    m_problems.clear();
}

const Manifest *Catalog::find(const QString &id) const
{
    for (const Manifest &m : m_extensions)
        if (m.id == id)
            return &m;
    return nullptr;
}

const Manifest *Catalog::ownerOf(const QString &contributionId) const
{
    for (const Manifest &m : m_extensions)
        if (contributionIds(m).contains(contributionId))
            return &m;
    return nullptr;
}

} // namespace Extension

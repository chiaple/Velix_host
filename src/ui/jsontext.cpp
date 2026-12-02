#include "ui/jsontext.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

// 把 JSON 解析出错的位置(第几个字符)换成"第几行第几列"，手改配置时好找
QString jsonErrorText(const QString &text, const QJsonParseError &error)
{
    const QByteArray utf8 = text.toUtf8();
    const QByteArray before = utf8.left(error.offset);
    const int line = before.count('\n') + 1;
    const int column = QString::fromUtf8(before.mid(before.lastIndexOf('\n') + 1)).size() + 1;
    return QObject::tr("JSON 格式有误（第 %1 行第 %2 列）：%3").arg(line).arg(column).arg(error.errorString());
}

// 去掉整行以 // 开头的注释行(前面可以有空格)。只认整行的，免得把字符串里的 "http://" 当成注释。
// 换成空行而不是删掉：JSON 出错时报的"第几行"还对得上编辑框里的行号
QString stripCommentLines(const QString &text)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        if (line.trimmed().startsWith(QLatin1String("//")))
            line.clear();
    }
    return lines.join(QLatin1Char('\n'));
}

// 排版 JSON 给人改。QJsonDocument::toJson 会把键按字母排，"type" 跑到每一步的最后，不好读；
// 这里把编号、名字、类型这几个放最前面，其余的照字母顺序
QString prettyJson(const QJsonValue &value, int indent)
{
    const QString pad(indent * 2, ' ');
    const QString inner((indent + 1) * 2, ' ');
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.isEmpty())
            return QStringLiteral("{}");
        static const QStringList kFirst = {"id", "name", "type", "manualSend"};
        QStringList keys;
        for (const QString &key : kFirst) {
            if (object.contains(key))
                keys.append(key);
        }
        for (const QString &key : object.keys()) {
            if (!kFirst.contains(key))
                keys.append(key);
        }
        QStringList parts;
        for (const QString &key : std::as_const(keys))
            parts.append(inner + prettyJson(key) + QStringLiteral(": ") + prettyJson(object.value(key), indent + 1));
        return QStringLiteral("{\n") + parts.join(QStringLiteral(",\n")) + QStringLiteral("\n") + pad + QStringLiteral("}");
    }
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        if (array.isEmpty())
            return QStringLiteral("[]");
        QStringList parts;
        for (const QJsonValue &item : array)
            parts.append(inner + prettyJson(item, indent + 1));
        return QStringLiteral("[\n") + parts.join(QStringLiteral(",\n")) + QStringLiteral("\n") + pad + QStringLiteral("]");
    }
    // 字符串、数字、true/false：借 QJsonDocument 转义(引号、换行这些)，包成一个元素的数组再去掉两边的 [ ]
    const QByteArray compact = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(compact.mid(1, compact.size() - 2));
}

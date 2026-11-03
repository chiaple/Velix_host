#include "data/commandstore.h"

#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

namespace {

// 只认 0-9 a-f A-F。不用 std::isxdigit：中文这类字符转成 char 是负数，传给它是未定义行为
bool isHexDigit(QChar c)
{
    const char16_t u = c.unicode();
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
}

} // namespace

QByteArray Command::payload(bool *ok) const
{
    if (format == Format::Hex)
        return parseHex(content, ok);
    if (ok)
        *ok = true;
    return content.toUtf8() + lineEnding;
}

QByteArray Command::parseHex(const QString &text, bool *ok)
{
    if (ok)
        *ok = false;

    // 按空白和逗号切成一段一段，每段是一个或几个字节
    static const QRegularExpression separators(QStringLiteral("[\\s,]+"));
    QByteArray bytes;
    for (QString token : text.split(separators, Qt::SkipEmptyParts)) {
        if (token.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
            token.remove(0, 2);
        if (token.size() == 1)
            token.prepend(QLatin1Char('0'));  // "5" 当成 05
        if (token.isEmpty() || token.size() % 2 != 0)
            return {};  // "ABC" 这种单数位，不知道该怎么拆

        for (const QChar c : token) {
            if (!isHexDigit(c))
                return {};
        }
        bytes += QByteArray::fromHex(token.toLatin1());
    }

    if (ok)
        *ok = true;
    return bytes;
}

CommandStore::CommandStore(QObject *parent)
    : QObject(parent)
{
}

int CommandStore::indexOf(const QString &id) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_commands.at(i).id == id)
            return i;
    }
    return -1;
}

QString CommandStore::add(Command command)
{
    // QUuid：随机生成的 128 位编号，几乎不可能重复，比"1、2、3"这样数下去安全：删了再加也不会撞号
    if (command.id.isEmpty() || indexOf(command.id) >= 0)
        command.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_commands.append(command);
    emit changed();
    return command.id;
}

void CommandStore::update(int index, const Command &command)
{
    if (index < 0 || index >= count())
        return;
    const QString id = m_commands.at(index).id;
    m_commands[index] = command;
    m_commands[index].id = id;
    emit changed();
}

void CommandStore::remove(int index)
{
    if (index < 0 || index >= count())
        return;
    m_commands.removeAt(index);
    emit changed();
}

QStringList CommandStore::groups() const
{
    QStringList result;
    for (const Command &command : m_commands) {
        if (!result.contains(command.group))
            result.append(command.group);
    }
    return result;
}

void CommandStore::moveTo(const QString &id, const QString &group, const QString &beforeId)
{
    const int from = indexOf(id);
    if (from < 0 || id == beforeId)
        return;
    Command command = m_commands.takeAt(from);  // takeAt：取出来并从列表里删掉
    command.group = group;

    int to = beforeId.isEmpty() ? -1 : indexOf(beforeId);
    if (to < 0) {
        // 放到这个组最后一条的后面；组里没有别的指令就放到整个列表最后
        to = int(m_commands.size());
        for (int i = int(m_commands.size()) - 1; i >= 0; --i) {
            if (m_commands.at(i).group == group) {
                to = i + 1;
                break;
            }
        }
    }
    m_commands.insert(to, command);
    emit changed();
}

void CommandStore::renameGroup(const QString &oldName, const QString &newName)
{
    if (oldName == newName)
        return;
    bool any = false;
    for (Command &command : m_commands) {
        if (command.group == oldName) {
            command.group = newName;
            any = true;
        }
    }
    if (any)
        emit changed();
}

// 每条存成 {"id": "...", "name": "停止", "content": "STOP", "format": "text", "lineEnding": "\r\n",
//          "group": "电机", "intervalMs": 1000}
// group、intervalMs 是后来加的：老文件里没有，读出来就是未分组、1000 ms
QJsonArray CommandStore::toJson() const
{
    QJsonArray array;
    for (const Command &command : m_commands) {
        array.append(QJsonObject{
            {"id", command.id},
            {"name", command.name},
            {"content", command.content},
            {"format", command.format == Command::Format::Hex ? "hex" : "text"},
            {"lineEnding", QString::fromLatin1(command.lineEnding)},
            {"group", command.group},
            {"intervalMs", command.intervalMs},
        });
    }
    return array;
}

void CommandStore::loadJson(const QJsonArray &array)
{
    m_commands.clear();
    for (const QJsonValue &value : array) {
        const QJsonObject json = value.toObject();
        Command command;
        command.id = json.value("id").toString();
        command.name = json.value("name").toString();
        command.content = json.value("content").toString();
        command.format = json.value("format").toString() == QLatin1String("hex") ? Command::Format::Hex
                                                                                  : Command::Format::Text;
        command.lineEnding = json.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
        command.group = json.value("group").toString().trimmed();
        command.intervalMs = qMax(Command::kMinIntervalMs, json.value("intervalMs").toInt(1000));
        // 编号缺了或者重复了(手改过文件)，补一个新的
        if (command.id.isEmpty() || indexOf(command.id) >= 0)
            command.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_commands.append(command);
    }
    emit changed();
}

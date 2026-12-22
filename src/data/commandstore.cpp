#include "data/commandstore.h"

#include "data/hexvalue.h"

#include <QJsonObject>
#include <QRegularExpression>
#include <QStringDecoder>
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
    if (format == Format::Hex) {
        QByteArray bytes = parseHex(content, ok);
        if (checksum != Checksum::Type::None && !bytes.isEmpty()) {
            const qsizetype from = qBound(qsizetype(0), qsizetype(checksumFrom), bytes.size());
            const quint32 value = Checksum::compute(checksum, QByteArrayView(bytes).sliced(from));
            bytes += Checksum::encode(value, Checksum::size(checksum), checksumBigEndian);
        }
        return bytes;
    }
    if (ok)
        *ok = true;
    if (format == Format::Modbus)
        return content.toUtf8() + '\n';  // Modbus 连接按行收命令，行尾设置不用
    return content.toUtf8() + lineEnding;
}

QString Command::formatName(Format format)
{
    switch (format) {
    case Format::Hex: return QStringLiteral("hex");
    case Format::Modbus: return QStringLiteral("modbus");
    case Format::Text: break;
    }
    return QStringLiteral("text");
}

Command::Format Command::formatFromName(const QString &name)
{
    if (name == QLatin1String("hex")) return Format::Hex;
    if (name == QLatin1String("modbus")) return Format::Modbus;
    return Format::Text;
}

bool Command::fill(const QString &name, double value, const QString &text, QString *error)
{
    if (textLike()) {
        content.replace(QStringLiteral("${") + name + QLatin1Char('}'), text);
        return true;
    }
    return HexValue::fill(&content, [&](const QString &key, double *out) {
        if (key != name) return false;
        *out = value;
        return true;
    }, error);
}

bool Command::hasPlaceholder(const QString &name) const
{
    if (textLike())
        return content.contains(QStringLiteral("${") + name + QLatin1Char('}'));
    return HexValue::contains(content, name);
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

QByteArray Command::unescape(const QString &text)
{
    QByteArray out;
    const QByteArray utf8 = text.toUtf8();  // 先转成字节：中文是多字节，按字节处理不会拆坏(转义符都是 ASCII)
    out.reserve(utf8.size());
    for (qsizetype i = 0; i < utf8.size(); ++i) {
        const char c = utf8[i];
        if (c != '\\' || i + 1 >= utf8.size()) {  // 不是反斜杠，或者反斜杠是最后一个字：原样
            out.append(c);
            continue;
        }
        const char next = utf8[i + 1];
        switch (next) {
        case 'n': out.append('\n'); ++i; continue;
        case 'r': out.append('\r'); ++i; continue;
        case 't': out.append('\t'); ++i; continue;
        case '0': out.append('\0'); ++i; continue;
        case '\\': out.append('\\'); ++i; continue;
        case 'x':
        case 'X':
            if (i + 3 < utf8.size() && isHexDigit(QChar(utf8[i + 2])) && isHexDigit(QChar(utf8[i + 3]))) {
                out.append(char(QByteArray::fromHex(utf8.mid(i + 2, 2)).at(0)));
                i += 3;
                continue;
            }
            break;
        default:
            break;
        }
        out.append(c);  // 认不出的：反斜杠原样留着，后面的字下一轮照常处理
    }
    return out;
}

QString Command::escapeForDisplay(const QByteArray &bytes)
{
    auto hexByte = [](uchar c) { return QStringLiteral("\\x") + QStringLiteral("%1").arg(c, 2, 16, QLatin1Char('0')).toUpper(); };
    QString shown;
    qsizetype start = 0;  // 一段可以直接显示的文字从哪开始
    // 把 [start, end) 这段攒着的可打印字节转成文字。是合法的 UTF-8(英文、中文)就照常显示；
    // 不是(比如 \xAA 这种单独的高位字节)，高位字节逐个写成 \xHH，不显示成乱码
    auto flush = [&](qsizetype end) {
        const QByteArray part = bytes.mid(start, end - start);
        QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString text = decoder(part);
        if (!decoder.hasError()) {
            shown += text;
            return;
        }
        for (const char ch : part) {
            const uchar c = uchar(ch);
            shown += c < 0x80 ? QString(QLatin1Char(ch)) : hexByte(c);
        }
    };
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const uchar c = uchar(bytes[i]);
        if (c >= 0x20 && c != 0x7f)
            continue;  // 可打印的(包括中文的多字节，都 >= 0x80)：攒着一起转
        flush(i);
        start = i + 1;
        if (c == '\n')
            shown += QStringLiteral("\\n");
        else if (c == '\r')
            shown += QStringLiteral("\\r");
        else if (c == '\t')
            shown += QStringLiteral("\\t");
        else
            shown += hexByte(c);
    }
    flush(bytes.size());
    return shown;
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
// 十六进制指令补校验时多三项 "checksum": "crc16-modbus", "checksumFrom": 0, "checksumBigEndian": false
// group、intervalMs、checksum 是后来加的：老文件里没有，读出来就是未分组、1000 ms、不加校验
QJsonArray CommandStore::toJson() const
{
    QJsonArray array;
    for (const Command &command : m_commands) {
        QJsonObject json{
            {"id", command.id},
            {"name", command.name},
            {"content", command.content},
            {"format", Command::formatName(command.format)},
            {"lineEnding", QString::fromLatin1(command.lineEnding)},
            {"group", command.group},
            {"intervalMs", command.intervalMs},
        };
        if (command.checksum != Checksum::Type::None) {
            json.insert("checksum", Checksum::name(command.checksum));
            json.insert("checksumFrom", command.checksumFrom);
            json.insert("checksumBigEndian", command.checksumBigEndian);
        }
        array.append(json);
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
        command.format = json.contains("format")
            ? Command::formatFromName(json.value("format").toString())
            : (json.value("hex").toBool() ? Command::Format::Hex : Command::Format::Text);
        command.lineEnding = json.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
        command.group = json.value("group").toString().trimmed();
        command.intervalMs = qMax(Command::kMinIntervalMs, json.value("intervalMs").toInt(1000));
        if (!Checksum::fromName(json.value("checksum").toString(), &command.checksum))
            command.checksum = Checksum::Type::None;  // 认不出(以后版本加的算法)：不加，不让整条读不进来
        command.checksumFrom = qMax(0, json.value("checksumFrom").toInt(0));
        command.checksumBigEndian = json.value("checksumBigEndian").toBool(false);
        // 编号缺了或者重复了(手改过文件)，补一个新的
        if (command.id.isEmpty() || indexOf(command.id) >= 0)
            command.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_commands.append(command);
    }
    emit changed();
}

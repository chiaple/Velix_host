#include "comm/ftpremote.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDate>
#include <QLocale>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTimeZone>
#include <QUrl>

namespace {

constexpr int kTimeoutMs = 15000;

QString tr(const char *text)
{
    return QCoreApplication::translate("FtpRemote", text);
}

QString lastSegment(const QString &path)
{
    return path.section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty);
}

}  // namespace

FtpRemote::FtpRemote(const QString &url, const QString &user, const QString &password)
    : m_user(user.isEmpty() ? QStringLiteral("anonymous") : user)
    , m_password(user.isEmpty() && password.isEmpty() ? QStringLiteral("anonymous@") : password)
{
    QString text = url.trimmed();
    if (!text.contains(QLatin1String("://")))
        text.prepend(QStringLiteral("ftp://"));
    const QUrl parsed(text);
    m_host = parsed.host();
    m_port = quint16(parsed.port(21));
    m_basePath = remoteNormalizePath(parsed.path(QUrl::FullyDecoded));
}

FtpRemote::~FtpRemote()
{
    disconnectControl();
}

void FtpRemote::disconnectControl()
{
    if (m_control) {
        if (m_control->state() == QAbstractSocket::ConnectedState) {
            m_control->write("QUIT\r\n");
            m_control->waitForBytesWritten(1000);
        }
        m_control->abort();
        m_control.reset();
    }
}

int FtpRemote::readReply(QString *reply, QString *error)
{
    // 回复可能有好几行："230-欢迎" … "230 登录成功"：一直读到"三位数字 + 空格"开头的那一行
    QString all;
    for (;;) {
        while (!m_control->canReadLine()) {
            if (!m_control->waitForReadyRead(kTimeoutMs)) {
                if (error)
                    *error = tr("服务器无响应：%1").arg(m_control->errorString());
                return -1;
            }
        }
        const QString line = QString::fromUtf8(m_control->readLine()).trimmed();
        all += line + QLatin1Char('\n');
        if (line.size() >= 4 && line.at(3) == QLatin1Char(' ') && line.left(3).toInt() >= 100) {
            if (reply)
                *reply = all.trimmed();
            return line.left(3).toInt();
        }
        if (line.size() == 3 && line.toInt() >= 100) {
            if (reply)
                *reply = all.trimmed();
            return line.toInt();
        }
    }
}

int FtpRemote::command(const QByteArray &cmd, QString *reply, QString *error)
{
    if (!cmd.isEmpty()) {
        m_control->write(cmd + "\r\n");
        if (!m_control->waitForBytesWritten(kTimeoutMs)) {
            if (error)
                *error = tr("无法发送命令：%1").arg(m_control->errorString());
            return -1;
        }
    }
    return readReply(reply, error);
}

bool FtpRemote::ensureConnected(QString *error)
{
    if (m_control && m_control->state() == QAbstractSocket::ConnectedState)
        return true;
    disconnectControl();
    if (m_host.isEmpty()) {
        *error = tr("服务器地址不正确");
        return false;
    }
    m_control = std::make_unique<QTcpSocket>();
    m_control->connectToHost(m_host, m_port);
    if (!m_control->waitForConnected(kTimeoutMs)) {
        *error = tr("无法连接 %1：%2").arg(m_host, m_control->errorString());
        disconnectControl();
        return false;
    }
    QString reply;
    if (readReply(&reply, error) != 220) {
        if (error->isEmpty())
            *error = tr("服务器拒绝连接：%1").arg(reply);
        disconnectControl();
        return false;
    }
    int code = command("USER " + m_user.toUtf8(), &reply, error);
    if (code == 331)
        code = command("PASS " + m_password.toUtf8(), &reply, error);
    if (code != 230) {
        if (code > 0)
            *error = tr("用户名或密码不正确(%1)").arg(reply);
        disconnectControl();
        return false;
    }
    command("OPTS UTF8 ON", nullptr, nullptr);  // 有的服务器不认，不影响
    if (command("TYPE I", &reply, error) != 200) {
        if (error->isEmpty())
            *error = reply;
        disconnectControl();
        return false;
    }
    return true;
}

int FtpRemote::parsePasvPort(const QString &reply, QHostAddress *host)
{
    static const QRegularExpression re(QStringLiteral("(\\d+),(\\d+),(\\d+),(\\d+),(\\d+),(\\d+)"));
    const auto m = re.match(reply);
    if (!m.hasMatch())
        return -1;
    if (host)
        host->setAddress(QStringLiteral("%1.%2.%3.%4").arg(m.captured(1), m.captured(2), m.captured(3), m.captured(4)));
    const int port = m.captured(5).toInt() * 256 + m.captured(6).toInt();
    return port > 0 && port < 65536 ? port : -1;
}

int FtpRemote::parseEpsvPort(const QString &reply)
{
    static const QRegularExpression re(QStringLiteral("\\(\\|\\|\\|(\\d+)\\|\\)"));
    const auto m = re.match(reply);
    if (!m.hasMatch())
        return -1;
    const int port = m.captured(1).toInt();
    return port > 0 && port < 65536 ? port : -1;
}

std::unique_ptr<QTcpSocket> FtpRemote::openData(QString *error)
{
    QString reply;
    int port = -1;
    if (command("EPSV", &reply, error) == 229)
        port = parseEpsvPort(reply);
    if (port < 0) {
        if (command("PASV", &reply, error) != 227 || (port = parsePasvPort(reply)) < 0) {
            if (error->isEmpty())
                *error = tr("服务器不支持被动模式：%1").arg(reply);
            return nullptr;
        }
    }
    error->clear();
    // 数据连接连控制连接同一台服务器：PASV 回复里的地址可能是服务器的内网地址，不用它
    auto data = std::make_unique<QTcpSocket>();
    data->connectToHost(m_control->peerAddress(), quint16(port));
    if (!data->waitForConnected(kTimeoutMs)) {
        *error = tr("无法建立数据连接：%1").arg(data->errorString());
        return nullptr;
    }
    return data;
}

bool FtpRemote::readAllData(QTcpSocket *data, QIODevice *out, qint64 total,
                            const std::function<bool(qint64, qint64)> &progress, QString *error)
{
    qint64 received = 0;
    for (;;) {
        if (data->bytesAvailable() == 0 && data->state() != QAbstractSocket::ConnectedState)
            break;
        if (data->bytesAvailable() == 0 && !data->waitForReadyRead(kTimeoutMs)) {
            if (data->state() != QAbstractSocket::ConnectedState)
                break;  // 对方传完关掉了
            *error = tr("传输超时");
            return false;
        }
        const QByteArray chunk = data->readAll();
        if (out->write(chunk) != chunk.size()) {
            *error = tr("无法写入本机文件：%1").arg(out->errorString());
            return false;
        }
        received += chunk.size();
        if (progress && !progress(received, total)) {
            *error = tr("已取消");
            return false;
        }
    }
    return true;
}

bool FtpRemote::parseMlsdLine(const QString &line, RemoteItem *item)
{
    const int space = line.indexOf(QLatin1Char(' '));
    if (space < 0)
        return false;
    const QString name = line.mid(space + 1);
    *item = RemoteItem{};
    item->name = name;
    for (const QString &fact : line.left(space).split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString key = fact.section(QLatin1Char('='), 0, 0).toLower();
        const QString value = fact.section(QLatin1Char('='), 1);
        if (key == QLatin1String("type")) {
            const QString type = value.toLower();
            if (type == QLatin1String("cdir") || type == QLatin1String("pdir"))
                return false;  // 当前目录、上一级
            item->isDir = type == QLatin1String("dir") || type.startsWith(QLatin1String("os.unix=slink"));
        } else if (key == QLatin1String("size")) {
            item->size = value.toLongLong();
        } else if (key == QLatin1String("modify")) {
            QDateTime time = QDateTime::fromString(value.left(14), QStringLiteral("yyyyMMddHHmmss"));
            time.setTimeZone(QTimeZone::UTC);
            item->modified = time;
        }
    }
    if (item->isDir)
        item->size = -1;
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..");
}

bool FtpRemote::parseListLine(const QString &line, RemoteItem *item)
{
    *item = RemoteItem{};
    // Unix：权限 链接数 用户 组 大小 月 日 时间/年 名字
    static const QRegularExpression unixRe(QStringLiteral(
        "^([dlbcps-])[rwxsStT-]{9}\\S*\\s+\\d+\\s+\\S+\\s+\\S+\\s+(\\d+)\\s+(\\w{3})\\s+(\\d{1,2})\\s+(\\d{1,2}:\\d{2}|\\d{4})\\s+(.+)$"));
    // Windows / IIS：日期 时间 <DIR> 或大小 名字
    static const QRegularExpression dos(QStringLiteral(
        "^(\\d{2})-(\\d{2})-(\\d{2,4})\\s+(\\d{1,2}):(\\d{2})(AM|PM)?\\s+(<DIR>|\\d+)\\s+(.+)$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = unixRe.match(line); m.hasMatch()) {
        const QChar type = m.captured(1).at(0);
        QString name = m.captured(6);
        if (type == QLatin1Char('l')) {
            name = name.section(QStringLiteral(" -> "), 0, 0);  // 链接："名字 -> 目标"
            item->isDir = true;  // 不知道指向什么：当文件夹，点进去不行会报错
        }
        item->isDir = item->isDir || type == QLatin1Char('d');
        item->name = name;
        item->size = item->isDir ? -1 : m.captured(2).toLongLong();
        const int month = QStringList{"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"}
                              .indexOf(m.captured(3).toLower()) + 1;
        const int day = m.captured(4).toInt();
        if (month > 0) {
            const QString timeOrYear = m.captured(5);
            if (timeOrYear.contains(QLatin1Char(':'))) {
                // 只有时间没有年份：半年之内的文件，年份取今年(日期在将来就是去年)
                const QDate today = QDate::currentDate();
                QDate date(today.year(), month, day);
                if (date > today.addDays(1))
                    date = date.addYears(-1);
                item->modified = QDateTime(date, QTime::fromString(timeOrYear.rightJustified(5, QLatin1Char('0')), QStringLiteral("HH:mm")));
            } else {
                item->modified = QDateTime(QDate(timeOrYear.toInt(), month, day), QTime(0, 0));
            }
        }
    } else if (const auto d = dos.match(line); d.hasMatch()) {
        item->name = d.captured(8);
        item->isDir = d.captured(7).compare(QLatin1String("<DIR>"), Qt::CaseInsensitive) == 0;
        item->size = item->isDir ? -1 : d.captured(7).toLongLong();
        int year = d.captured(3).toInt();
        if (year < 100)
            year += year < 70 ? 2000 : 1900;
        int hour = d.captured(4).toInt();
        const QString ampm = d.captured(6).toUpper();
        if (ampm == QLatin1String("PM") && hour < 12)
            hour += 12;
        if (ampm == QLatin1String("AM") && hour == 12)
            hour = 0;
        item->modified = QDateTime(QDate(year, d.captured(1).toInt(), d.captured(2).toInt()), QTime(hour, d.captured(5).toInt()));
    } else {
        return false;
    }
    return !item->name.isEmpty() && item->name != QLatin1String(".") && item->name != QLatin1String("..");
}

bool FtpRemote::list(const QString &path, QList<RemoteItem> *items, QString *error)
{
    closeStream();
    // 连接可能被服务器闲置断开：失败了重连再试一次
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        const QString dir = fullPath(path);
        const QByteArray encoded = dir.toUtf8();
        bool useList = false;
        for (int round = 0; round < 2; ++round) {
            auto data = openData(error);
            if (!data)
                break;
            QString reply;
            const int code = command((useList ? "LIST -a " : "MLSD ") + encoded, &reply, error);
            if (code == 500 || code == 501 || code == 502 || code == 504) {
                useList = true;  // 服务器不认 MLSD
                data->abort();
                continue;
            }
            if (code != 150 && code != 125) {
                data->abort();
                if (code > 0)
                    *error = code == 550 ? tr("在线位置中不存在该路径") : reply;
                return false;
            }
            QBuffer buffer;
            buffer.open(QIODevice::WriteOnly);
            if (!readAllData(data.get(), &buffer, -1, nullptr, error))
                return false;
            data->abort();
            if (readReply(&reply, error) != 226 && !error->isEmpty())
                return false;
            const QString base = remoteNormalizePath(path);
            for (const QString &raw : QString::fromUtf8(buffer.data()).split(QLatin1Char('\n'))) {
                const QString line = raw.trimmed();
                RemoteItem item;
                if (line.isEmpty() || !(useList ? parseListLine(line, &item) : parseMlsdLine(line, &item)))
                    continue;
                item.path = remoteJoinPath(base, item.name);
                items->append(item);
            }
            return true;
        }
        disconnectControl();
        if (error->isEmpty())
            *error = tr("服务器不支持列出文件夹");
    }
    return false;
}

bool FtpRemote::download(const QString &path, QIODevice *out, const std::function<bool(qint64, qint64)> &progress,
                         QString *error)
{
    closeStream();
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        const QByteArray encoded = fullPath(path).toUtf8();
        QString reply;
        qint64 total = -1;
        if (command("SIZE " + encoded, &reply, error) == 213)
            total = reply.section(QLatin1Char(' '), 1).trimmed().toLongLong();
        auto data = openData(error);
        if (!data) {
            disconnectControl();
            continue;
        }
        const int code = command("RETR " + encoded, &reply, error);
        if (code != 150 && code != 125) {
            data->abort();
            if (code > 0) {
                *error = code == 550 ? tr("在线位置中不存在该文件(%1)").arg(lastSegment(path)) : reply;
                return false;
            }
            disconnectControl();
            continue;
        }
        if (!readAllData(data.get(), out, total, progress, error)) {
            data->abort();
            disconnectControl();  // 传到一半停下：控制连接的状态说不准，断开重连
            return false;
        }
        data->abort();
        const int done = readReply(&reply, error);
        if (done != 226 && done != 250) {
            if (done > 0)
                *error = reply;
            return false;
        }
        return true;
    }
    return false;
}

bool FtpRemote::upload(const QString &path, QIODevice *in, qint64 size, const std::function<bool(qint64, qint64)> &progress,
                       QString *error)
{
    closeStream();
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!in->seek(0)) {
            *error = tr("无法读取本机文件：%1").arg(in->errorString());
            return false;
        }
        if (!ensureConnected(error))
            return false;
        const QByteArray encoded = fullPath(path).toUtf8();
        auto data = openData(error);
        if (!data) {
            disconnectControl();
            continue;
        }
        QString reply;
        const int code = command("STOR " + encoded, &reply, error);
        if (code != 150 && code != 125) {
            data->abort();
            if (code > 0) {
                *error = code == 550 || code == 553 ? tr("无法写入在线位置：目标文件夹不存在或没有写入权限")
                                                    : tr("无法写入在线位置：%1").arg(reply);
                return false;
            }
            disconnectControl();
            continue;
        }
        qint64 sent = 0;
        QByteArray buffer(256 * 1024, Qt::Uninitialized);
        bool ok = true;
        while (ok) {
            const qint64 n = in->read(buffer.data(), buffer.size());
            if (n < 0) {
                *error = tr("无法读取本机文件：%1").arg(in->errorString());
                ok = false;
                break;
            }
            if (n == 0)
                break;
            data->write(buffer.constData(), n);
            while (data->bytesToWrite() > 0) {
                if (!data->waitForBytesWritten(kTimeoutMs)) {
                    *error = tr("传输超时");
                    ok = false;
                    break;
                }
            }
            sent += n;
            if (ok && progress && !progress(sent, size)) {
                *error = tr("已取消");
                ok = false;
            }
        }
        if (!ok) {
            data->abort();
            disconnectControl();
            return false;
        }
        // 关掉数据连接表示传完了
        data->disconnectFromHost();
        if (data->state() != QAbstractSocket::UnconnectedState)
            data->waitForDisconnected(kTimeoutMs);
        const int done = readReply(&reply, error);
        if (done != 226 && done != 250) {
            if (done > 0)
                *error = reply;
            return false;
        }
        return true;
    }
    return false;
}

void FtpRemote::closeStream()
{
    if (!m_stream)
        return;
    // 传到一半停下：控制连接上还欠着一个回复，状态说不准，断开重连
    m_stream->abort();
    m_stream.reset();
    disconnectControl();
}

bool FtpRemote::read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total, QString *error)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        data->clear();
        const bool resumed = m_stream && m_streamPath == path && m_streamPos == offset;
        if (!resumed) {
            closeStream();
            if (!ensureConnected(error))
                return false;
            const QByteArray encoded = fullPath(path).toUtf8();
            QString reply;
            m_streamTotal = -1;
            if (command("SIZE " + encoded, &reply, error) == 213)
                m_streamTotal = reply.section(QLatin1Char(' '), 1).trimmed().toLongLong();
            if (m_streamTotal >= 0 && offset >= m_streamTotal) {
                *total = m_streamTotal;
                return true;
            }
            auto socket = openData(error);
            if (!socket) {
                disconnectControl();
                continue;
            }
            if (offset > 0 && command("REST " + QByteArray::number(offset), &reply, error) != 350) {
                socket->abort();
                *error = tr("服务器不支持从指定位置读取，无法在线播放");
                return false;
            }
            const int code = command("RETR " + encoded, &reply, error);
            if (code != 150 && code != 125) {
                socket->abort();
                if (code > 0) {
                    *error = code == 550 ? tr("在线位置中不存在该文件(%1)").arg(lastSegment(path)) : reply;
                    return false;
                }
                disconnectControl();
                continue;
            }
            m_stream = std::move(socket);
            m_streamPath = path;
            m_streamPos = offset;
        }
        *total = m_streamTotal;
        bool timedOut = false;
        while (data->size() < length) {
            if (m_stream->bytesAvailable() == 0) {
                if (m_stream->state() != QAbstractSocket::ConnectedState)
                    break;  // 对方传完关掉了
                if (!m_stream->waitForReadyRead(kTimeoutMs) && m_stream->bytesAvailable() == 0
                    && m_stream->state() == QAbstractSocket::ConnectedState) {
                    timedOut = true;
                    break;
                }
                continue;
            }
            data->append(m_stream->read(length - data->size()));
        }
        if (timedOut) {
            closeStream();
            *error = tr("传输超时");
            return false;
        }
        // 接着读的连接已经断了(比如闲置太久)：重新开始
        if (resumed && data->isEmpty() && (m_streamTotal < 0 || offset < m_streamTotal)) {
            closeStream();
            continue;
        }
        m_streamPos += data->size();
        if (data->size() < length) {
            // 读到末尾：收下 226，控制连接还能接着用
            m_stream.reset();
            QString reply, ignored;
            readReply(&reply, &ignored);
            if (m_streamTotal < 0)
                *total = m_streamPos;
        }
        return true;
    }
    return false;
}

bool FtpRemote::makeDir(const QString &path, QString *error)
{
    closeStream();
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        QString reply;
        const int code = command("MKD " + fullPath(path).toUtf8(), &reply, error);
        if (code == 257)
            return true;
        if (code <= 0) {
            disconnectControl();
            continue;
        }
        // 550 可能是已经有了：列一下上一级看看
        const QString parent = remoteNormalizePath(path).section(QLatin1Char('/'), 0, -2);
        QList<RemoteItem> items;
        QString listError;
        if (list(parent, &items, &listError)) {
            for (const RemoteItem &item : items) {
                if (item.path == remoteNormalizePath(path)) {
                    if (item.isDir)
                        return true;
                    *error = tr("在线位置中已有同名文件");
                    return false;
                }
            }
        }
        *error = tr("无法新建文件夹：%1").arg(reply);
        return false;
    }
    return false;
}

bool FtpRemote::remove(const QString &path, bool isDir, QString *error)
{
    closeStream();
    if (remoteNormalizePath(path) == QLatin1String("/")) {
        *error = tr("不能删除在线位置的根目录");
        return false;
    }
    if (isDir) {
        // FTP 只能删空文件夹：先把里面的删掉
        QList<RemoteItem> items;
        if (!list(path, &items, error)) {
            if (*error != tr("在线位置中不存在该路径"))
                return false;
            error->clear();  // 在线已经没有了
            return true;
        }
        for (const RemoteItem &item : items)
            if (!remove(item.path, item.isDir, error))
                return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        QString reply;
        const int code = command((isDir ? "RMD " : "DELE ") + fullPath(path).toUtf8(), &reply, error);
        if (code == 250 || code == 200)
            return true;
        if (code <= 0) {
            disconnectControl();
            continue;
        }
        *error = tr("无法删除：%1").arg(reply);
        return false;
    }
    return false;
}

bool FtpRemote::rename(const QString &path, const QString &newPath, QString *error)
{
    closeStream();
    for (int attempt = 0; attempt < 2; ++attempt) {
        error->clear();
        if (!ensureConnected(error))
            return false;
        // 目标已存在时有的服务器会直接覆盖：先看一下
        const QString target = remoteNormalizePath(newPath);
        if (target.compare(remoteNormalizePath(path), Qt::CaseInsensitive) != 0) {
            QList<RemoteItem> items;
            QString listError;
            if (list(target.section(QLatin1Char('/'), 0, -2), &items, &listError)) {
                for (const RemoteItem &item : items) {
                    if (item.path == target) {
                        *error = tr("在线位置中已有同名的文件或文件夹");
                        return false;
                    }
                }
            }
        }
        QString reply;
        int code = command("RNFR " + fullPath(path).toUtf8(), &reply, error);
        if (code <= 0) {
            disconnectControl();
            continue;
        }
        if (code != 350) {
            *error = code == 550 ? tr("在线位置中不存在该路径") : tr("无法重命名：%1").arg(reply);
            return false;
        }
        code = command("RNTO " + fullPath(newPath).toUtf8(), &reply, error);
        if (code == 250)
            return true;
        if (code <= 0) {
            disconnectControl();
            return false;
        }
        *error = tr("无法重命名：%1").arg(reply);
        return false;
    }
    return false;
}

#include "ui/localmediaserver.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUuid>

#include <memory>

#include "comm/remotefs.h"
#include "data/remoteconnections.h"

namespace {

constexpr qint64 kChunkBytes = 128LL * 1024;
constexpr qint64 kHighWaterBytes = 512LL * 1024;
constexpr int kMaxHeaderBytes = 64 * 1024;
// 在线文件：每次向在线位置读 1 MB；发给浏览器还没发出去的超过 2 MB 就先不读
constexpr qint64 kRemoteBlockBytes = 1024LL * 1024;
constexpr qint64 kRemoteHighWaterBytes = 2LL * 1024 * 1024;

// 解析 Range 头。返回 false 表示超出范围(416)
bool parseRange(const QByteArray &rangeHeader, qint64 totalSize, qint64 *start, qint64 *end, bool *hasRange)
{
    *hasRange = false;
    *start = 0;
    *end = qMax<qint64>(0, totalSize - 1);
    if (rangeHeader.toLower().startsWith("bytes=")) {
        const QByteArray spec = rangeHeader.mid(6).split(',').first().trimmed();
        const int dash = spec.indexOf('-');
        if (dash >= 0) {
            const QByteArray left = spec.left(dash).trimmed();
            const QByteArray right = spec.mid(dash + 1).trimmed();
            bool okLeft = false;
            bool okRight = false;
            if (!left.isEmpty()) {
                *start = left.toLongLong(&okLeft);
                *end = right.isEmpty() ? qMax<qint64>(0, totalSize - 1) : right.toLongLong(&okRight);
                *hasRange = okLeft && (right.isEmpty() || okRight);
            } else if (!right.isEmpty()) {
                const qint64 suffix = right.toLongLong(&okRight);
                if (okRight && suffix > 0) {
                    *start = qMax<qint64>(0, totalSize - suffix);
                    *end = qMax<qint64>(0, totalSize - 1);
                    *hasRange = true;
                }
            }
        }
    }
    if (totalSize > 0 && *hasRange && (*start < 0 || *start >= totalSize || *end < *start))
        return false;
    if (totalSize == 0) {
        *start = 0;
        *end = -1;
        *hasRange = false;
    } else {
        *end = qMin(totalSize - 1, *end);
    }
    return true;
}

QByteArray mimeForPath(const QString &path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == QLatin1String("mp4"))
        return QByteArrayLiteral("video/mp4");
    if (ext == QLatin1String("m4v"))
        return QByteArrayLiteral("video/x-m4v");
    if (ext == QLatin1String("mov"))
        return QByteArrayLiteral("video/quicktime");
    if (ext == QLatin1String("webm"))
        return QByteArrayLiteral("video/webm");
    if (ext == QLatin1String("mkv"))
        return QByteArrayLiteral("video/x-matroska");
    if (ext == QLatin1String("avi"))
        return QByteArrayLiteral("video/x-msvideo");
    if (ext == QLatin1String("ogv"))
        return QByteArrayLiteral("video/ogg");
    if (ext == QLatin1String("m3u8"))
        return QByteArrayLiteral("application/vnd.apple.mpegurl");
    if (ext == QLatin1String("mp3"))
        return QByteArrayLiteral("audio/mpeg");
    if (ext == QLatin1String("wav"))
        return QByteArrayLiteral("audio/wav");
    if (ext == QLatin1String("ogg"))
        return QByteArrayLiteral("audio/ogg");
    if (ext == QLatin1String("m4a"))
        return QByteArrayLiteral("audio/mp4");
    if (ext == QLatin1String("png"))
        return QByteArrayLiteral("image/png");
    if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg"))
        return QByteArrayLiteral("image/jpeg");
    return QByteArrayLiteral("application/octet-stream");
}

void sendErrorResponse(QTcpSocket *socket, int code, const QByteArray &reason, const QByteArray &extraHeaders = {})
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray resp;
    resp += "HTTP/1.1 " + QByteArray::number(code) + ' ' + reason + "\r\n";
    resp += "Access-Control-Allow-Origin: *\r\n";
    resp += "Connection: close\r\n";
    resp += "Content-Length: 0\r\n";
    resp += extraHeaders;
    resp += "\r\n";
    socket->write(resp);
    socket->disconnectFromHost();
}

struct StreamPump
{
    QFile file;
    qint64 remaining = 0;
};

} // namespace

LocalMediaServer *LocalMediaServer::instance()
{
    static LocalMediaServer *s_instance = nullptr;
    if (!s_instance)
        s_instance = new LocalMediaServer(qApp);
    return s_instance;
}

LocalMediaServer::LocalMediaServer(QObject *parent)
    : QObject(parent)
    , m_sessionToken(QUuid::createUuid().toString(QUuid::Id128))
{
    ensureStarted();
}

LocalMediaServer::~LocalMediaServer() = default;

void LocalMediaServer::ensureStarted()
{
    if (!m_server) {
        m_server = new QTcpServer(this);
        connect(m_server, &QTcpServer::newConnection, this, &LocalMediaServer::handleConnection);
    }
    if (!m_server->isListening())
        m_server->listen(QHostAddress::LocalHost, 0);
}

quint16 LocalMediaServer::port() const
{
    return (m_server && m_server->isListening()) ? m_server->serverPort() : 0;
}

QString LocalMediaServer::urlForPath(const QString &filePath)
{
    const QString clean = filePath.trimmed();
    if (clean.isEmpty())
        return {};
    ensureStarted();
    const quint16 p = port();
    if (p == 0)
        return {};

    QString token = m_pathToToken.value(clean);
    if (token.isEmpty()) {
        token = QUuid::createUuid().toString(QUuid::Id128);
        m_pathToToken.insert(clean, token);
        m_tokenToPath.insert(token, clean);
    }
    const QString fileName = QFileInfo(clean).fileName();
    const QString encodedName = QString::fromLatin1(QUrl::toPercentEncoding(fileName.isEmpty() ? QStringLiteral("media") : fileName));
    return QStringLiteral("http://127.0.0.1:%1/%2/%3/%4")
        .arg(p)
        .arg(m_sessionToken, token, encodedName);
}

void LocalMediaServer::unregisterPath(const QString &filePath)
{
    const QString token = m_pathToToken.take(filePath.trimmed());
    if (!token.isEmpty())
        m_tokenToPath.remove(token);
}

void LocalMediaServer::handleConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *socket = m_server->nextPendingConnection();
        if (!socket)
            continue;
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);

        auto buf = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buf, handled] {
            if (*handled)
                return;
            buf->append(socket->readAll());
            const int endIdx = buf->indexOf("\r\n\r\n");
            if (endIdx < 0) {
                if (buf->size() > kMaxHeaderBytes) {
                    *handled = true;
                    sendErrorResponse(socket, 431, "Request Header Fields Too Large");
                }
                return;
            }
            *handled = true;
            processHttpRequest(socket, buf->left(endIdx));
        });
    }
}

void LocalMediaServer::processHttpRequest(QTcpSocket *socket, const QByteArray &rawHeaders)
{
    const QList<QByteArray> lines = rawHeaders.split('\n');
    if (lines.isEmpty()) {
        sendErrorResponse(socket, 400, "Bad Request");
        return;
    }

    const QList<QByteArray> reqLine = lines.first().trimmed().split(' ');
    if (reqLine.size() < 2) {
        sendErrorResponse(socket, 400, "Bad Request");
        return;
    }

    const QByteArray method = reqLine.at(0).toUpper();
    if (method == "OPTIONS") {
        sendErrorResponse(socket, 204, "No Content",
                          "Access-Control-Allow-Methods: GET, HEAD, OPTIONS\r\n"
                          "Access-Control-Allow-Headers: Range\r\n"
                          "Access-Control-Max-Age: 86400\r\n");
        return;
    }
    if (method != "GET" && method != "HEAD") {
        sendErrorResponse(socket, 405, "Method Not Allowed");
        return;
    }

    const QString path = QUrl::fromEncoded(reqLine.at(1)).path();
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() < 2 || parts.at(0) != m_sessionToken) {
        sendErrorResponse(socket, 403, "Forbidden");
        return;
    }

    if (const auto source = m_remoteSources.value(parts.at(1))) {
        QByteArray range;
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon > 0 && line.left(colon).trimmed().toLower() == "range") {
                range = line.mid(colon + 1).trimmed();
                break;
            }
        }
        serveRemote(socket, method, range, source);
        return;
    }

    const QString diskPath = m_tokenToPath.value(parts.at(1));
    if (diskPath.isEmpty()) {
        sendErrorResponse(socket, 404, "Not Found");
        return;
    }

    auto pump = std::make_shared<StreamPump>();
    pump->file.setFileName(diskPath);
    if (!pump->file.open(QIODevice::ReadOnly)) {
        sendErrorResponse(socket, 404, "Not Found");
        return;
    }

    QByteArray rangeHeader;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon > 0 && line.left(colon).trimmed().toLower() == "range") {
            rangeHeader = line.mid(colon + 1).trimmed();
            break;
        }
    }

    const qint64 totalSize = pump->file.size();
    bool hasRange = false;
    qint64 start = 0;
    qint64 end = 0;
    if (!parseRange(rangeHeader, totalSize, &start, &end, &hasRange)) {
        sendErrorResponse(socket, 416, "Range Not Satisfiable",
                          "Content-Range: bytes */" + QByteArray::number(totalSize) + "\r\n");
        return;
    }

    const qint64 contentLen = (totalSize == 0) ? 0 : (end - start + 1);
    QByteArray header;
    header += hasRange ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
    header += "Content-Type: " + mimeForPath(diskPath) + "\r\n";
    header += "Accept-Ranges: bytes\r\n";
    header += "Content-Length: " + QByteArray::number(contentLen) + "\r\n";
    if (hasRange) {
        header += "Content-Range: bytes " + QByteArray::number(start) + "-" + QByteArray::number(end)
                  + "/" + QByteArray::number(totalSize) + "\r\n";
    }
    header += "Cache-Control: no-store\r\n";
    header += "Access-Control-Allow-Origin: *\r\n";
    header += "Access-Control-Expose-Headers: Content-Range, Content-Length, Accept-Ranges\r\n";
    header += "Connection: close\r\n";
    header += "\r\n";
    socket->write(header);

    if (method == "HEAD" || contentLen == 0) {
        socket->disconnectFromHost();
        return;
    }

    if (!pump->file.seek(start)) {
        socket->disconnectFromHost();
        return;
    }
    pump->remaining = contentLen;

    auto writeMore = [socket, pump]() {
        if (!socket || socket->state() != QAbstractSocket::ConnectedState)
            return;
        while (pump->remaining > 0 && socket->bytesToWrite() < kHighWaterBytes) {
            const QByteArray chunk = pump->file.read(qMin(pump->remaining, kChunkBytes));
            if (chunk.isEmpty()) {
                pump->remaining = 0;
                break;
            }
            socket->write(chunk);
            pump->remaining -= chunk.size();
        }
        if (pump->remaining <= 0) {
            pump->file.close();
            socket->disconnectFromHost();
        }
    };

    connect(socket, &QTcpSocket::bytesWritten, socket, [writeMore](qint64) { writeMore(); });
    writeMore();
}

// ───────────────────────── 在线文件 ─────────────────────────

struct LocalMediaServer::RemoteSource
{
    QString connectionId;
    QString path;
    QPointer<RemoteFs> fs;
    qint64 total = -1;  // 第一次读到之后记下
};

QString LocalMediaServer::urlForRemote(const QString &remoteRef)
{
    const RemoteRef ref = RemoteRef::parse(remoteRef);
    if (!ref.isValid())
        return {};
    ensureStarted();
    const quint16 p = port();
    if (p == 0)
        return {};
    QString token = m_remoteToToken.value(remoteRef);
    if (token.isEmpty()) {
        token = QUuid::createUuid().toString(QUuid::Id128);
        auto source = std::make_shared<RemoteSource>();
        source->connectionId = ref.connectionId;
        source->path = ref.path;
        m_remoteSources.insert(token, source);
        m_remoteToToken.insert(remoteRef, token);
    }
    const QString fileName = ref.path.section(QLatin1Char('/'), -1);
    const QString encodedName = QString::fromLatin1(QUrl::toPercentEncoding(fileName.isEmpty() ? QStringLiteral("media") : fileName));
    return QStringLiteral("http://127.0.0.1:%1/%2/%3/%4").arg(p).arg(m_sessionToken, token, encodedName);
}

void LocalMediaServer::serveRemote(QTcpSocket *socket, const QByteArray &method, const QByteArray &rangeHeader,
                                   const std::shared_ptr<RemoteSource> &source)
{
    if (!source->fs && m_remoteOpener)
        source->fs = m_remoteOpener(source->connectionId, this);
    if (!source->fs) {
        sendErrorResponse(socket, 404, "Not Found");
        return;
    }
    if (source->total >= 0) {
        streamRemote(socket, method, rangeHeader, source);
        return;
    }
    // 还不知道文件多大：先读 1 字节，回复里带着总大小
    const quint64 tag = m_nextTag++;
    QPointer<QTcpSocket> guard(socket);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(source->fs, &RemoteFs::rangeRead, socket,
                          [=, this](quint64 got, const QByteArray &, qint64 total, const QString &error) {
        if (got != tag)
            return;
        disconnect(*connection);
        if (!guard)
            return;
        if (!error.isEmpty() || total < 0) {
            sendErrorResponse(guard, error.isEmpty() ? 502 : 404, error.isEmpty() ? "Bad Gateway" : "Not Found");
            return;
        }
        source->total = total;
        streamRemote(guard, method, rangeHeader, source);
    });
    source->fs->readRange(source->path, 0, 1, tag);
}

void LocalMediaServer::streamRemote(QTcpSocket *socket, const QByteArray &method, const QByteArray &rangeHeader,
                                    const std::shared_ptr<RemoteSource> &source)
{
    const qint64 totalSize = source->total;
    bool hasRange = false;
    qint64 start = 0;
    qint64 end = 0;
    if (!parseRange(rangeHeader, totalSize, &start, &end, &hasRange)) {
        sendErrorResponse(socket, 416, "Range Not Satisfiable",
                          "Content-Range: bytes */" + QByteArray::number(totalSize) + "\r\n");
        return;
    }
    const qint64 contentLen = totalSize == 0 ? 0 : end - start + 1;
    QByteArray header;
    header += hasRange ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
    header += "Content-Type: " + mimeForPath(source->path) + "\r\n";
    header += "Accept-Ranges: bytes\r\n";
    header += "Content-Length: " + QByteArray::number(contentLen) + "\r\n";
    if (hasRange)
        header += "Content-Range: bytes " + QByteArray::number(start) + "-" + QByteArray::number(end) + "/"
                  + QByteArray::number(totalSize) + "\r\n";
    header += "Cache-Control: no-store\r\n";
    header += "Access-Control-Allow-Origin: *\r\n";
    header += "Access-Control-Expose-Headers: Content-Range, Content-Length, Accept-Ranges\r\n";
    header += "Connection: close\r\n\r\n";
    socket->write(header);
    if (method == "HEAD" || contentLen == 0) {
        socket->disconnectFromHost();
        return;
    }

    // 一块一块地从在线位置读：浏览器那边还没收完的不多了才读下一块
    struct Pump
    {
        qint64 offset = 0;
        qint64 end = 0;
        quint64 tag = 0;
        bool pending = false;
    };
    auto pump = std::make_shared<Pump>();
    pump->offset = start;
    pump->end = end;
    QPointer<QTcpSocket> guard(socket);
    QPointer<RemoteFs> fs = source->fs;
    const QString path = source->path;
    auto more = [=, this] {
        if (!guard || !fs || guard->state() != QAbstractSocket::ConnectedState || pump->pending)
            return;
        if (pump->offset > pump->end) {
            guard->disconnectFromHost();
            return;
        }
        if (guard->bytesToWrite() >= kRemoteHighWaterBytes)
            return;
        pump->pending = true;
        pump->tag = m_nextTag++;
        fs->readRange(path, pump->offset, qMin(kRemoteBlockBytes, pump->end - pump->offset + 1), pump->tag);
    };
    connect(fs, &RemoteFs::rangeRead, socket, [=](quint64 tag, const QByteArray &data, qint64, const QString &error) {
        if (tag != pump->tag || !pump->pending)
            return;
        pump->pending = false;
        if (!guard)
            return;
        if (!error.isEmpty() || data.isEmpty()) {
            guard->abort();  // 已经发了响应头：只能断开，浏览器会重试或报错
            return;
        }
        guard->write(data);
        pump->offset += data.size();
        more();
    });
    connect(socket, &QTcpSocket::bytesWritten, socket, [more](qint64) { more(); });
    more();
}

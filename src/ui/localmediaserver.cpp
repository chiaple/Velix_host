#include "ui/localmediaserver.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUuid>

#include <limits>
#include <memory>

#include "comm/remotefs.h"
#include "data/remoteconnections.h"

namespace {

constexpr qint64 kChunkBytes = 128LL * 1024;
constexpr qint64 kHighWaterBytes = 512LL * 1024;
constexpr int kMaxHeaderBytes = 64 * 1024;
// 在线文件：按 1 MB 对齐分块缓存并向前预读，最多同时在途 2 块、向前预读 8 块(8 MB)，每文件最多缓存 24 块(24 MB)
constexpr qint64 kRemoteBlockBytes = 1024LL * 1024;
constexpr qint64 kRemoteHighWaterBytes = 4LL * 1024 * 1024;
constexpr int kRemotePrefetchBlocks = 8;
constexpr int kRemoteMaxInFlight = 2;
constexpr int kRemoteCacheBlocks = 24;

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
    struct CachedBlock
    {
        QByteArray data;
        quint64 lastUse = 0;
    };

    QString connectionId;
    QString path;
    QPointer<RemoteFs> fs;
    QMetaObject::Connection fsConn;
    qint64 total = -1;  // 第一次读到之后记下
    bool probing = false;
    quint64 probeTag = 0;

    // 按块号(offset / kRemoteBlockBytes)缓存已读的完整块，LRU 淘汰
    QHash<qint64, CachedBlock> cache;
    quint64 useTick = 0;
    // 正在读取的块：blockIndex -> tag，以及 tag -> blockIndex
    QHash<qint64, quint64> inFlight;
    QHash<quint64, qint64> tagToBlock;
    // 等着拿到 total 后才能发 HTTP 头的连接
    QList<std::function<void(const QString &)>> probeWaiters;
    // 正在向 socket 写数据的活跃流(块到齐或出错时通知它们继续)
    using PumpCallback = std::function<void(qint64, const QString &)>;
    QList<std::weak_ptr<PumpCallback>> activePumps;

    void touch(qint64 block)
    {
        auto it = cache.find(block);
        if (it != cache.end())
            it->lastUse = ++useTick;
    }

    void put(qint64 block, const QByteArray &data)
    {
        cache.insert(block, CachedBlock{data, ++useTick});
        while (cache.size() > kRemoteCacheBlocks) {
            qint64 oldestKey = -1;
            quint64 oldestTick = std::numeric_limits<quint64>::max();
            for (auto it = cache.cbegin(); it != cache.cend(); ++it) {
                if (it->lastUse < oldestTick) {
                    oldestTick = it->lastUse;
                    oldestKey = it.key();
                }
            }
            if (oldestKey < 0)
                break;
            cache.remove(oldestKey);
        }
    }

    void notifyPumps(qint64 block, const QString &error)
    {
        QList<std::shared_ptr<PumpCallback>> live;
        live.reserve(activePumps.size());
        for (int i = activePumps.size() - 1; i >= 0; --i) {
            if (auto cb = activePumps.at(i).lock())
                live.append(std::move(cb));
            else
                activePumps.removeAt(i);
        }
        for (const auto &cb : live)
            (*cb)(block, error);
    }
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

bool LocalMediaServer::ensureRemoteFs(const std::shared_ptr<RemoteSource> &source)
{
    if (!source->fs) {
        if (!m_remoteOpener)
            return false;
        source->fs = m_remoteOpener(source->connectionId, this);
        if (!source->fs)
            return false;
        source->inFlight.clear();
        source->tagToBlock.clear();
        source->probing = false;
        source->fsConn = connect(source->fs, &RemoteFs::rangeRead, this,
                                 [source](quint64 tag, const QByteArray &data, qint64 total, const QString &error) {
            if (source->probing && tag == source->probeTag) {
                source->probing = false;
                if (error.isEmpty() && total >= 0) {
                    source->total = total;
                    if (total > 0) {
                        const qint64 expected0 = qMin(kRemoteBlockBytes, total);
                        if (data.size() == expected0)
                            source->put(0, data);
                    }
                }
                const auto waiters = std::move(source->probeWaiters);
                source->probeWaiters.clear();
                for (const auto &w : waiters)
                    w(error);
                return;
            }
            const auto it = source->tagToBlock.find(tag);
            if (it == source->tagToBlock.end())
                return;
            const qint64 block = it.value();
            source->tagToBlock.erase(it);
            source->inFlight.remove(block);
            if (!error.isEmpty() || data.isEmpty()) {
                source->notifyPumps(block, error.isEmpty() ? QStringLiteral("empty") : error);
                return;
            }
            source->put(block, data);
            source->notifyPumps(block, QString());
        });
    }
    return true;
}

bool LocalMediaServer::requestRemoteBlock(const std::shared_ptr<RemoteSource> &source, qint64 block, bool demand)
{
    if (!source->fs || source->total <= 0 || block < 0)
        return false;
    const qint64 offset = block * kRemoteBlockBytes;
    if (offset >= source->total)
        return false;
    if (source->cache.contains(block) || source->inFlight.contains(block))
        return false;
    if (!demand && source->inFlight.size() >= kRemoteMaxInFlight)
        return false;
    const qint64 len = qMin(kRemoteBlockBytes, source->total - offset);
    const quint64 tag = m_nextTag++;
    source->inFlight.insert(block, tag);
    source->tagToBlock.insert(tag, block);
    source->fs->readRange(source->path, offset, len, tag);
    return true;
}

void LocalMediaServer::serveRemote(QTcpSocket *socket, const QByteArray &method, const QByteArray &rangeHeader,
                                   const std::shared_ptr<RemoteSource> &source)
{
    if (!ensureRemoteFs(source)) {
        sendErrorResponse(socket, 404, "Not Found");
        return;
    }
    if (source->total >= 0) {
        streamRemote(socket, method, rangeHeader, source);
        return;
    }
    // 还不知道文件多大：直接顺手读第 0 块(1 MB)，同时拿到总大小并缓存开头，省掉一次往返
    QPointer<QTcpSocket> guard(socket);
    source->probeWaiters.append([=, this](const QString &error) {
        if (!guard)
            return;
        if (!error.isEmpty() || source->total < 0) {
            sendErrorResponse(guard, error.isEmpty() ? 502 : 404, error.isEmpty() ? "Bad Gateway" : "Not Found");
            return;
        }
        streamRemote(guard, method, rangeHeader, source);
    });
    if (!source->probing) {
        source->probing = true;
        source->probeTag = m_nextTag++;
        source->fs->readRange(source->path, 0, kRemoteBlockBytes, source->probeTag);
    }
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

    // 从块缓存往 socket 写，同时在后台预读后面的块，避免每 1 MB 都停下来等网络往返
    struct Pump
    {
        qint64 offset = 0;
        qint64 end = 0;
        qint64 waitingBlock = -1;
    };
    auto pump = std::make_shared<Pump>();
    pump->offset = start;
    pump->end = end;
    QPointer<QTcpSocket> guard(socket);

    auto step = std::make_shared<RemoteSource::PumpCallback>();
    *step = [guard, pump, source, this](qint64 eventBlock, const QString &error) {
        if (!guard || guard->state() != QAbstractSocket::ConnectedState)
            return;
        if (!error.isEmpty()) {
            if (eventBlock == pump->waitingBlock)
                guard->abort();  // 已经发了响应头：只能断开，播放器会重试或报错
            return;
        }
        while (guard && guard->state() == QAbstractSocket::ConnectedState
               && pump->offset <= pump->end && guard->bytesToWrite() < kRemoteHighWaterBytes) {
            const qint64 block = pump->offset / kRemoteBlockBytes;
            const auto it = source->cache.constFind(block);
            if (it == source->cache.constEnd()) {
                pump->waitingBlock = block;
                requestRemoteBlock(source, block, true);
                break;
            }
            source->touch(block);
            const QByteArray &blk = it->data;
            const qint64 inBlockOffset = pump->offset - block * kRemoteBlockBytes;
            const qint64 avail = blk.size() - inBlockOffset;
            if (avail <= 0) {
                guard->abort();
                return;
            }
            const qint64 take = qMin(avail, pump->end - pump->offset + 1);
            guard->write(blk.constData() + inBlockOffset, take);
            pump->offset += take;
            pump->waitingBlock = -1;
        }
        if (pump->offset > pump->end) {
            guard->disconnectFromHost();
            return;
        }
        // 向前预读：趁播放器还在消费前面的数据，提前把后面几块拉进缓存
        if (source->total > 0) {
            const qint64 baseBlock = pump->offset / kRemoteBlockBytes;
            const qint64 maxBlock = qMin((source->total - 1) / kRemoteBlockBytes, pump->end / kRemoteBlockBytes);
            const qint64 limit = qMin(maxBlock, baseBlock + kRemotePrefetchBlocks);
            for (qint64 b = baseBlock; b <= limit && source->inFlight.size() < kRemoteMaxInFlight; ++b)
                requestRemoteBlock(source, b, false);
        }
    };
    source->activePumps.append(step);
    connect(socket, &QTcpSocket::bytesWritten, socket, [step](qint64) { (*step)(-1, QString()); });
    (*step)(-1, QString());
}

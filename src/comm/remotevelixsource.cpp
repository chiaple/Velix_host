#include "comm/remotevelixsource.h"
#include "comm/remoteaccess.h"
#include <QUuid>
#ifdef VELIX_HAS_WEBSOCKETS
#include "comm/relaychannel.h"
#endif

#include <QHostAddress>
#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStringDecoder>
#include <QTimer>
#include <QUrlQuery>
#include <QtEndian>

#include <cmath>
#include <cstring>
#include <limits>

namespace {

QString cleanChannelPart(QString text)
{
    return text.replace(QLatin1Char(','), QLatin1Char(' '))
        .replace(QLatin1Char('['), QLatin1Char('('))
        .replace(QLatin1Char(']'), QLatin1Char(')'))
        .replace(QLatin1Char('\r'), QLatin1Char(' '))
        .replace(QLatin1Char('\n'), QLatin1Char(' '))
        .trimmed();
}

bool isPrintableUtf8Text(const QByteArray &data)
{
    for (unsigned char c : data) {
        if (c == '\r' || c == '\n' || c == '\t')
            continue;
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = decoder(data);
    return !decoder.hasError() && decoded.toUtf8() == data;
}

} // namespace

static const QByteArray &clientInstanceId()
{
    static const auto id = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    return id;
}

RemoteVelixSource::RemoteVelixSource(QObject *parent)
    : DataSource(parent)
    , m_nam(new QNetworkAccessManager(this))
    , m_pollTimer(new QTimer(this))
{
    m_pollTimer->setSingleShot(true);
    connect(m_pollTimer, &QTimer::timeout, this, &RemoteVelixSource::poll);
}

RemoteVelixSource::~RemoteVelixSource()
{
    close();
}

QUrl RemoteVelixSource::normalizeBaseUrl(const QString &input)
{
    const QString text = input.trimmed();
    if (text.isEmpty()) return {};
    const bool bare = !text.contains("://");
    QUrl url(bare ? "https://" + text : text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery()
        || url.hasFragment() || (url.scheme() != "http" && url.scheme() != "https")) return {};

    static const QRegularExpression share("^/d/([0-9a-fA-F]{24})/?$");
    const auto match = share.match(url.path());
    if (match.hasMatch()) {
        url.setPath("/d/" + match.captured(1).toLower());
        return url;
    }
    if (!url.path().isEmpty() && url.path() != "/" && url.path() != "/mcp" && url.path() != "/index.html")
        return {};
    // 省略协议时仅推断首次探测的地址。实际传输类型由服务端标识决定。
    const QHostAddress ip(url.host());
    if (bare && (ip.isLoopback() || ip.isPrivateUse() || ip.isLinkLocal()
                 || url.host() == "localhost" || url.host().endsWith(".local") || !url.host().contains('.')
                 || url.port() == 27410)) {
        url.setScheme("http");
        if (url.port() < 0) url.setPort(27410);
    }
    url.setPath("/");
    return url;
}

bool RemoteVelixSource::open(const QString &url, const QString &authToken, int intervalMs, QString *error)
{
    const QUrl base = normalizeBaseUrl(url);
    if (!base.isValid()) {
        if (error)
            *error = tr("请输入有效的局域网地址、中转域名或分享链接");
        return false;
    }

    close();
    if (base.path().startsWith("/d/")) {
#ifdef VELIX_HAS_WEBSOCKETS
        if (!RelayChannel::validEndpoint(base) || !RelayChannel::validSecret(authToken.trimmed())
            || base.path() != "/d/" + RelayChannel::deviceId(authToken.trimmed())) {
            if (error) *error = tr("请检查公网链接和对应的访问密钥，公网地址须使用 HTTPS");
            return false;
        }
#else
        if (error) *error = tr("当前版本未启用 WebSocket 中转");
        return false;
#endif
    }
    m_baseUrl = base;
    m_authToken = authToken.trimmed();
    m_intervalMs = qBound(30, intervalMs, 10000);
    m_consecutiveErrors = 0;
    m_lastChannelHeader.clear();
    m_lastTerminalLines.clear();
    m_terminalPrimed = false;

    m_rtt = -1;
    m_age.invalidate();
    setConnecting(true);
#ifndef __EMSCRIPTEN__
    if (base.path() == "/") {
        // 探测不带任何密钥，拒绝重定向和未知服务。关闭连接时沿用轮询请求的取消逻辑。
        QUrl health = base;
        health.setPath("/health");
        QNetworkRequest req(health);
        req.setTransferTimeout(5000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        auto *reply = m_nam->get(req);
        m_pollReply = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            m_pollReply = nullptr;
            reply->deleteLater();
            const auto body = reply->read(4096).trimmed();
            const auto info = QJsonDocument::fromJson(body).object();
            const bool ok = reply->error() == QNetworkReply::NoError
                         && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
            if (ok && info.value("app") == "Velix" && info.value("status") == "ok") {
                if (!info.value("authRequired").toBool(true)) m_authToken.clear();
                beginTransport();
                return;
            }
            QString reason = tr("无法识别远端 Velix 服务，请检查地址、端口和网络");
            if (ok && (reply->rawHeader("X-Velix-Service") == "relay" || body == "ok")) {
#ifdef VELIX_HAS_WEBSOCKETS
                if (!RelayChannel::validEndpoint(m_baseUrl)) {
                    reason = tr("公网中转请使用 HTTPS 地址");
                } else if (!RelayChannel::validSecret(m_authToken)) {
                    reason = tr("请填写现场端提供的 64 位访问密钥");
                } else {
                    m_baseUrl.setPath("/d/" + RelayChannel::deviceId(m_authToken));
                    beginTransport();
                    return;
                }
#else
                reason = tr("当前版本未启用 WebSocket 中转");
#endif
            }
            emit errorOccurred(reason);
            close();
        });
        return true;
    }
#endif
    beginTransport();
    return true;
}

void RemoteVelixSource::beginTransport()
{
    if (m_baseUrl.path() == "/")
        m_authToken = RemoteAccess::directToken(m_authToken);
#ifdef VELIX_HAS_WEBSOCKETS
    m_retry = 0;
    m_usingStream = true;
    startStream();
#else
    poll();
#endif
}

void RemoteVelixSource::close()
{
    m_pollTimer->stop();
    m_writable = false;
#ifdef VELIX_HAS_WEBSOCKETS
    m_usingStream = false;
    dropStream();
#endif
    if (m_pollReply) {
        m_pollReply->disconnect(this);
        m_pollReply->abort();
        m_pollReply->deleteLater();
        m_pollReply = nullptr;
    }
    const bool wasOnline = m_open;
    const bool wasOpen = isOpen();
    m_deviceOpen = false;
    m_nextFrame = -1;
    m_deviceDescription.clear();
    m_open = false;
    setConnecting(false);
    if (wasOpen)
        emit closed();
    if (wasOnline)
        emit sessionClosed();
}

void RemoteVelixSource::setConnecting(bool connecting)
{
    if (m_connecting == connecting)
        return;
    m_connecting = connecting;
    emit connectingChanged();
}

QString RemoteVelixSource::description() const
{
    if (m_mirror && !m_deviceDescription.isEmpty())
        return m_deviceDescription;
    if (!m_baseUrl.isValid())
        return tr("远程 Velix");
    return m_baseUrl.port() > 0
               ? QStringLiteral("%1:%2").arg(m_baseUrl.host()).arg(m_baseUrl.port())
               : m_baseUrl.host();
}

void RemoteVelixSource::poll()
{
    if ((!m_open && !m_connecting) || m_pollReply)
        return;

#ifdef VELIX_HAS_WEBSOCKETS
    if (m_usingStream) { startStream(); return; }
#endif
    m_cycleClock.start();
    QUrl url = m_baseUrl;
    url.setPath(QStringLiteral("/api/snapshot"));
    QUrlQuery query;
    {
        query.addQueryItem("samples", "1");
        if (m_nextFrame >= 0) {
            query.addQueryItem("session", m_deviceSession);
            query.addQueryItem("next", QString::number(m_nextFrame));
        }
    }
    if (m_requestFiles) {
        query.addQueryItem("files", "1");
        m_requestFiles = false;
    }
    url.setQuery(query);
    QNetworkRequest req(url);
#ifndef __EMSCRIPTEN__
    req.setRawHeader("X-Velix-Client", clientInstanceId());
#endif
    req.setTransferTimeout(qMax(3000, m_intervalMs * 5));
    if (!m_authToken.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + m_authToken.toUtf8());

    QNetworkReply *reply = m_nam->get(req);
    m_pollReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (m_pollReply == reply)
            m_pollReply = nullptr;
        handleSnapshotReply(reply);
    });
}

void RemoteVelixSource::handleSnapshotReply(QNetworkReply *reply)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const auto netErr = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (!m_open && !m_connecting)
        return;

    if (status == 200 && reply->property("beforeWrite").toBool()) {
        m_pollTimer->start(0);
        return;
    }
    if (status == 401) {
        emit errorOccurred(tr("远端 Velix 拒绝访问：访问密钥无效或缺失"));
        close();
        return;
    }
    if (netErr != QNetworkReply::NoError || status != 200) {
        if (m_connecting) {
            emit errorOccurred(tr("无法连接到远端 Velix（%1）：%2").arg(description(), errStr));
            close();
            return;
        }
        if (++m_consecutiveErrors >= 5) {
            emit errorOccurred(tr("与远端 Velix 断开连接：%1").arg(errStr));
            close();
            return;
        }
        m_pollTimer->start(qMax(500, m_intervalMs));
        return;
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (m_connecting) {
            emit errorOccurred(tr("远端返回了无法识别的数据格式"));
            close();
        } else {
            m_pollTimer->start(m_intervalMs);
        }
        return;
    }

    m_rtt = int(m_cycleClock.elapsed());
    handleSnapshot(doc.object(), nullptr);
}

void RemoteVelixSource::handleSnapshot(const QJsonObject &snap, const QByteArray *binary)
{
    m_consecutiveErrors = 0;
    m_writable = snap.value("allowWrite").toBool();
    if (m_connecting) {
        m_open = true;
        setConnecting(false);
        if (!m_mirror) emit opened();
        const bool writable = snap.value(QStringLiteral("allowWrite")).toBool();
        emit notice(tr("已连接远端 Velix：%1（%2，%3）")
                        .arg(description(), writable ? tr("允许远程控制") : tr("仅只读监控"))
                        .arg(binary ? QStringLiteral("WebSocket") : tr("HTTP 轮询 %1 ms").arg(m_intervalMs)));
    }
    if (m_mirror) {
        const auto connection = snap.value("state").toObject().value("connection").toObject();
        const bool connected = connection.value("status").toString() == "connected";
        const QString session = connection.value("session").toString();
        if (m_deviceOpen && (!connected || session != m_deviceSession)) {
            m_deviceOpen = false;
            m_nextFrame = -1;
            emit closed();
        }
        m_deviceDescription = connection.value("description").toString();
        if (connected && !m_deviceOpen) {
            m_deviceSession = session;
            m_deviceOpen = true;
            m_lastChannelHeader.clear();
            emit opened();
        }
    }
    emit snapshotReceived(snap);

    // 1. 通道头(#CH / #DT)与实时采样帧(JustFloat)
    const QJsonArray channels = snap.value(QStringLiteral("channels")).toArray();
    const auto waveform = snap.value("waveform").toObject();
    const bool waitingForData = waveform.value("totalFrames").toInteger(-1) == 0;
    bool catchUp = false;
    if (!m_mirror) {
        const auto session = snap.value("state").toObject().value("connection").toObject().value("session").toString();
        if (session != m_deviceSession) {
            m_deviceSession = session;
            m_nextFrame = -1;
        }
    }
    if ((binary && waveform.contains("count")) || waveform.contains("samplesF32LE")) {
        const qint64 first = waveform.value("firstFrame").toInteger(-1);
        const int count = waveform.value("count").toInt(-1);
        const qint64 total = waveform.value("totalFrames").toInteger(-1);
        const QByteArray bytes = binary ? *binary : QByteArray::fromBase64(waveform.value("samplesF32LE").toString().toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
        if (isOpen() && first >= 0 && count >= 0 && count <= 16384 && total - count >= first
            && !channels.isEmpty() && bytes.size() <= 1048576 && bytes.size() == channels.size() * count * 4) {
            QList<float> samples(bytes.size() / 4);
            for (qsizetype i = 0; i < samples.size(); ++i) {
                const auto bits = qFromLittleEndian<quint32>(bytes.constData() + 4 * i);
                std::memcpy(samples.data() + i, &bits, sizeof(bits));
            }
            if (m_nextFrame >= 0 && first > m_nextFrame)
                emit notice(tr("远端缓冲区已覆盖 %1 帧，波形保留对应空白").arg(first - m_nextFrame));
            m_latest = total;
            m_stepUs = waveform.value("frameIntervalUs").toDouble();
            m_age.start();
            m_nextFrame = first + count;
            catchUp = m_nextFrame < total;
            emit mirrorSamples(first, channels, samples, waveform.value("frameIntervalUs").toDouble());
        }
    } else if (isOpen() && !waitingForData && !channels.isEmpty()) {
        QStringList names;
        names.reserve(channels.size());
        QByteArray frame;
        frame.reserve(channels.size() * 4 + 4);
        bool anyFinite = false;
        for (const QJsonValue &v : channels) {
            const QJsonObject ch = v.toObject();
            const QString name = cleanChannelPart(ch.value(QStringLiteral("name")).toString());
            const QString unit = cleanChannelPart(ch.value(QStringLiteral("unit")).toString());
            const QString label = name.isEmpty() ? QStringLiteral("CH%1").arg(names.size()) : name;
            names << (unit.isEmpty() ? label : QStringLiteral("%1[%2]").arg(label, unit));

            const QJsonValue val = ch.value(QStringLiteral("value"));
            const float f = val.isDouble() ? float(val.toDouble()) : std::numeric_limits<float>::quiet_NaN();
            if (std::isfinite(f))
                anyFinite = true;
            char bytes[4];
            std::memcpy(bytes, &f, 4);
            frame.append(bytes, 4);
        }
        const QString header = QStringLiteral("#CH %1\r\n#DT %2ms\r\n")
                                   .arg(names.join(QLatin1Char(',')))
                                   .arg(m_intervalMs);
        if (header != m_lastChannelHeader) {
            m_lastChannelHeader = header;
            emit bytesReceived(header.toUtf8());
        }
        if (anyFinite) {
            frame.append("\x00\x00\x80\x7f", 4);
            emit bytesReceived(frame);
        }
    }

    // 2. 转发远端终端新增行
    QStringList termLines;
    for (const QJsonValue &v : snap.value(QStringLiteral("terminal")).toArray())
        termLines.append(v.toString());
    emitTerminalDiff(termLines);

    if (binary || !m_open) return;
    const bool dragging = (m_dragActivity.isValid() && m_dragActivity.elapsed() < 250)
                          || !snap.value("workspace").toObject().value("dragPreview").toObject().isEmpty();
    const int period = dragging ? qMin(32, m_intervalMs) : m_intervalMs;
    const int remaining = int(qMax<qint64>(10, period - m_cycleClock.elapsed()));
    m_pollTimer->start(catchUp ? 0 : remaining);
}

void RemoteVelixSource::emitTerminalDiff(const QStringList &lines)
{
    if (!m_terminalPrimed) {
        m_terminalPrimed = true;
        m_lastTerminalLines = lines;
        return;
    }
    if (lines == m_lastTerminalLines)
        return;

    // 找出 m_lastTerminalLines 尾部与 lines 头部的最长重叠，只转发新增的尾巴
    qsizetype overlap = 0;
    const qsizetype maxOverlap = qMin(m_lastTerminalLines.size(), lines.size());
    for (qsizetype k = maxOverlap; k > 0; --k) {
        bool match = true;
        for (qsizetype i = 0; i < k; ++i) {
            if (m_lastTerminalLines.at(m_lastTerminalLines.size() - k + i) != lines.at(i)) {
                match = false;
                break;
            }
        }
        if (match) {
            overlap = k;
            break;
        }
    }

    QByteArray out;
    for (qsizetype i = overlap; i < lines.size(); ++i) {
        out.append(lines.at(i).toUtf8());
        out.append("\r\n");
    }
    m_lastTerminalLines = lines;
    if (!out.isEmpty()) {
        // 桌面终端里也会出现数据行，不能再解析一遍追加到已解码的波形。
        if (m_mirror) emit mirrorTerminal(out);
        else emit bytesReceived(out);
    }
}

qint64 RemoteVelixSource::write(const QByteArray &data)
{
    if (!isOpen() || data.isEmpty())
        return -1;
    if (!writable()) {
        emit notice(online() ? tr("远端 Velix 当前为只读模式，请在现场端「设置 → 远程控制」开启允许写入与控制设备")
                             : tr("远程服务已断开"));
        return -1;
    }

    QJsonObject args;
    if (isPrintableUtf8Text(data)) {
        args.insert(QStringLiteral("data"), QString::fromUtf8(data));
        args.insert(QStringLiteral("hex"), false);
        args.insert(QStringLiteral("line_ending"), QStringLiteral("NONE"));
    } else {
        args.insert(QStringLiteral("data"), QString::fromLatin1(data.toHex(' ').toUpper()));
        args.insert(QStringLiteral("hex"), true);
    }

    callTool("send_command", args, [this](bool ok, const QString &error) {
        if (!ok) emit notice(tr("远端 Velix 执行指令失败：%1").arg(error));
    });
    return data.size();
}

void RemoteVelixSource::callTool(const QString &name, const QJsonObject &args,
                                 std::function<void(bool, QString)> done)
{
    if (!writable()) {
        done(false, online() ? tr("远程服务仅允许查看") : tr("远程服务已断开"));
        return;
    }
    QJsonObject payload{{"name", name}, {"arguments", args}};
#ifdef VELIX_HAS_WEBSOCKETS
    if (m_usingStream) {
        const auto id = ++m_requestId;
        payload.insert("id", id);
        m_calls.insert(id, std::move(done));
        QTimer::singleShot(name == "run_flow" ? 120000 : 10000, this, [this, id] {
            auto cb = m_calls.take(id);
            if (cb) cb(false, tr("远程操作超时，执行结果未知"));
        });
        m_ws->sendTextMessage(QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact)));
        return;
    }
#endif
    QUrl url = m_baseUrl;
    url.setPath(QStringLiteral("/api/tool"));
    QNetworkRequest req(url);
#ifndef __EMSCRIPTEN__
    req.setRawHeader("X-Velix-Client", clientInstanceId());
#endif
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(name == "run_flow" ? 120000 : 10000);
    if (!m_authToken.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + m_authToken.toUtf8());

    QNetworkReply *reply = m_nam->post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    const bool preview = args.value("action").toString() == "preview_drag";
    if (preview) m_dragActivity.start();
    connect(reply, &QNetworkReply::finished, this, [this, reply, name, preview, done = std::move(done)] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString errStr = reply->errorString();
        const auto err = reply->error();
        reply->deleteLater();
        const auto obj = QJsonDocument::fromJson(body).object();
        const bool ok = err == QNetworkReply::NoError && status == 200 && obj.value("ok").toBool();
        // 避免把写入前发出的轮询结果套回刚提交的布局或连接参数。
        if (ok && !preview && m_pollReply && (name == "manage_workspace_page" || name == "manage_workspace_tile" || name == "control_connection" || name == "control_automation"))
            m_pollReply->setProperty("beforeWrite", true);
        done(ok, obj.value("output").toString(ok ? QString() : errStr));
    });
}

double RemoteVelixSource::lagMs(double displayedEnd) const
{
    if (!isOpen() || m_nextFrame < 0 || !m_age.isValid() || m_latest <= 0 || m_stepUs <= 0 || m_rtt < 0)
        return -1;
    // 两端系统时钟不必对齐。以最近一批的桌面帧号为锚，估算单程传输和显示缓冲。
    const double end = std::isfinite(displayedEnd) ? displayedEnd : double(m_nextFrame);
    return qMax(0.0, m_latest - end) * m_stepUs / 1000.0 + m_rtt * 0.5 + m_age.elapsed();
}

#ifdef VELIX_HAS_WEBSOCKETS
void RemoteVelixSource::dropStream()
{
    m_streamReady = false;
    m_rtt = -1;
    if (auto *ws = m_ws) {
        m_ws = nullptr;
        ws->disconnect(this);
        ws->abort();
        ws->deleteLater();
    }
    const auto calls = std::exchange(m_calls, {});
    for (const auto &done : calls)
        done(false, tr("远程连接中断，执行结果未知，未自动重发"));
}

void RemoteVelixSource::streamFailed()
{
    if (!m_ws) return;
    const int closeCode = int(m_ws->closeCode());
    dropStream();
    if (!m_usingStream) return;
    if (m_baseUrl.path().startsWith("/d/")) {
        if (!m_open) {
            if (closeCode == 4008 || ++m_retry >= 3) {
                const QString reason = closeCode == 4004
                    ? tr("现场端未在线，或访问密钥与现场端不一致")
                    : closeCode == 4008
                    ? tr("该设备当前查看人数已达上限（最多 8 个），请稍后重试")
                    : tr("无法通过公网中转连接现场端，请检查网络、中转服务和访问密钥");
                emit errorOccurred(reason);
                close();
                return;
            }
            emit notice(closeCode == 4004 ? tr("正在等待现场端上线…") : tr("公网中转暂不可用，正在重试"));
            m_pollTimer->start(500 << (m_retry - 1));
            return;
        }
        m_retry = qMin(5, m_retry + 1);
        emit notice(closeCode == 4004 ? tr("现场端已离线，正在等待恢复并重连")
                    : closeCode == 4008 ? tr("该设备查看人数已达上限，正在等待重连")
                                        : tr("公网中转暂不可用，正在重连"));
        m_pollTimer->start(500 << (m_retry - 1));
        return;
    }
    if (!m_open || ++m_retry > 3) {
        m_writable = false;
        m_usingStream = false;
        emit notice(tr("WebSocket 不可用，切换到 HTTP 轮询"));
        m_pollTimer->start(0);
    } else {
        emit notice(tr("WebSocket 中断，正在按帧号恢复"));
        m_pollTimer->start(250 << (m_retry - 1));
    }
}

void RemoteVelixSource::startStream()
{
    const bool relay = m_baseUrl.path().startsWith("/d/");
    auto *ws = new RelayChannel(this, relay ? m_authToken : QString());
    m_ws = ws;
    auto *heartbeat = new QTimer(ws);
    m_lastPacket.start();
    connect(heartbeat, &QTimer::timeout, this, [this, ws] {
        if (ws != m_ws) return;
        if (m_lastPacket.elapsed() > (m_streamReady ? 6000 : (m_baseUrl.path().startsWith("/d/") ? 15000 : 3000))) {
            streamFailed();
            return;
        }
        if (m_streamReady && !m_pingClock.isValid()) {
            m_pingClock.start();
            ws->sendTextMessage("ping");
        }
    });
    heartbeat->start(1000);
    connect(ws, &RelayChannel::disconnected, this, &RemoteVelixSource::streamFailed);
    connect(ws, &RelayChannel::connected, this, [this, ws, relay] {
        QJsonObject hello{{"token", relay ? QString() : m_authToken}, {"session", m_deviceSession}, {"next", m_nextFrame}};
        hello.insert("client", QString::fromLatin1(clientInstanceId()));
#ifndef __EMSCRIPTEN__
        hello.insert("kind", QStringLiteral("desktop"));
#else
        hello.insert("kind", QStringLiteral("web"));
        if (relay) hello.insert("wantConfig", true);
#endif
        ws->sendTextMessage(QString::fromUtf8(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
        m_pingClock.start();
        ws->sendTextMessage("ping");
    });
    connect(ws, &RelayChannel::textMessageReceived, this, [this](const QString &message) {
        if (message == "pong") {
            if (m_pingClock.isValid()) m_rtt = int(m_pingClock.elapsed());
            m_pingClock.invalidate();
            return;
        }
        if (message == "unauthorized") {
            emit errorOccurred(tr("远端 Velix 拒绝访问：访问密钥无效或缺失"));
            close();
            return;
        }
        const auto obj = QJsonDocument::fromJson(message.toUtf8()).object();
        if (obj.value("config").isObject()) {
            emit remoteConfigReceived(obj.value("config").toObject());
            return;
        }
        auto cb = m_calls.take(obj.value("id").toInteger());
        if (cb) cb(obj.value("ok").toBool(), obj.value("output").toString());
    });
    // 二进制消息 = 4 字节小端 JSON 长度 + UTF-8 状态 + 帧优先的 float32 样本。
    connect(ws, &RelayChannel::binaryMessageReceived, this, [this, ws, snap = QJsonObject{}](const QByteArray &packet) mutable {
        if (packet.size() < 4) return;
        const auto length = qFromLittleEndian<quint32>(packet.constData());
        if (length > quint64(packet.size() - 4)) return;
        const auto delta = QJsonDocument::fromJson(packet.mid(4, length)).object();
        if (!delta.contains("waveform")) { streamFailed(); return; }
        for (auto it = delta.begin(); it != delta.end(); ++it)
            snap.insert(it.key(), it.value());
        if (!snap.contains("state")) { streamFailed(); return; }
        const auto data = packet.mid(4 + length);
        m_streamReady = true;
        m_retry = 0;
        m_lastPacket.start();
        handleSnapshot(snap, &data);
        if (ws != m_ws) return;
        ws->sendTextMessage(m_requestFiles ? "ack-files" : "ack");
        m_requestFiles = false;
    });
    QUrl url = m_baseUrl;
    url.setScheme(url.scheme() == "https" ? "wss" : "ws");
    url.setPath(relay ? "/viewer/" + url.path().mid(3) : QStringLiteral("/api/live"));
    ws->open(url);
}
#endif

#include "comm/remotevelixsource.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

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
    return true;
}

} // namespace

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
    QString trimmed = input.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (!trimmed.contains(QStringLiteral("://")))
        trimmed.prepend(QStringLiteral("http://"));
    QUrl url(trimmed);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))
        || url.host().isEmpty()) {
        return {};
    }
    url.setPath(QStringLiteral("/"));
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

bool RemoteVelixSource::open(const QString &url, const QString &authToken, int intervalMs, QString *error)
{
    const QUrl base = normalizeBaseUrl(url);
    if (!base.isValid()) {
        if (error)
            *error = tr("请输入有效的远端地址（例如 http://192.168.1.50:27410）");
        return false;
    }

    close();
    m_baseUrl = base;
    m_authToken = authToken.trimmed();
    m_intervalMs = qBound(30, intervalMs, 10000);
    m_consecutiveErrors = 0;
    m_lastChannelHeader.clear();
    m_lastTerminalLines.clear();
    m_terminalPrimed = false;

    setConnecting(true);
    poll();
    return true;
}

void RemoteVelixSource::close()
{
    m_pollTimer->stop();
    if (m_pollReply) {
        m_pollReply->disconnect(this);
        m_pollReply->abort();
        m_pollReply->deleteLater();
        m_pollReply = nullptr;
    }
    const bool wasOpen = m_open;
    m_open = false;
    setConnecting(false);
    if (wasOpen)
        emit closed();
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

    m_cycleClock.start();
    QUrl url = m_baseUrl;
    url.setPath(QStringLiteral("/api/snapshot"));
    QNetworkRequest req(url);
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

    if (status == 401) {
        emit errorOccurred(tr("远端 Velix 拒绝访问：访问令牌无效或缺失"));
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

    m_consecutiveErrors = 0;
    const QJsonObject snap = doc.object();
    if (m_connecting) {
        m_open = true;
        setConnecting(false);
        emit opened();
        const bool writable = snap.value(QStringLiteral("allowWrite")).toBool();
        emit notice(tr("已连接远端 Velix：%1（%2，轮询 %3 ms）")
                        .arg(description(), writable ? tr("允许远程控制") : tr("仅只读监控"))
                        .arg(m_intervalMs));
    }

    // 1. 通道头(#CH / #DT)与实时采样帧(JustFloat)
    const QJsonArray channels = snap.value(QStringLiteral("channels")).toArray();
    if (!channels.isEmpty()) {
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

    const int remaining = int(qMax<qint64>(10, m_intervalMs - m_cycleClock.elapsed()));
    m_pollTimer->start(remaining);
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
    if (!out.isEmpty())
        emit bytesReceived(out);
}

qint64 RemoteVelixSource::write(const QByteArray &data)
{
    if (!m_open || data.isEmpty())
        return -1;

    QJsonObject args;
    if (isPrintableUtf8Text(data)) {
        args.insert(QStringLiteral("data"), QString::fromUtf8(data));
        args.insert(QStringLiteral("hex"), false);
        args.insert(QStringLiteral("line_ending"), QStringLiteral("NONE"));
    } else {
        args.insert(QStringLiteral("data"), QString::fromLatin1(data.toHex(' ').toUpper()));
        args.insert(QStringLiteral("hex"), true);
    }

    const QJsonObject payload{
        {QStringLiteral("name"), QStringLiteral("send_command")},
        {QStringLiteral("arguments"), args},
    };

    QUrl url = m_baseUrl;
    url.setPath(QStringLiteral("/api/tool"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(5000);
    if (!m_authToken.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + m_authToken.toUtf8());

    QNetworkReply *reply = m_nam->post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString errStr = reply->errorString();
        const auto err = reply->error();
        reply->deleteLater();
        if (status == 403) {
            emit notice(tr("远端 Velix 处于仅只读模式，已拒绝发送指令"));
        } else if (err != QNetworkReply::NoError || status != 200) {
            emit notice(tr("向远端 Velix 发送指令失败：%1").arg(errStr));
        } else {
            const QJsonObject obj = QJsonDocument::fromJson(body).object();
            if (!obj.value(QStringLiteral("ok")).toBool(true))
                emit notice(tr("远端 Velix 执行指令失败：%1").arg(obj.value(QStringLiteral("output")).toString()));
        }
    });
    return data.size();
}

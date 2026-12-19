#include "comm/relaychannel.h"
#include "monocypher.h"
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include "comm/remoteaccess.h"
#include <QHostAddress>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace {
QByteArray randomBytes(int size)
{
    QByteArray bytes(size, Qt::Uninitialized);
#ifdef __EMSCRIPTEN__
    EM_ASM({ globalThis.crypto.getRandomValues(HEAPU8.subarray($0, $0 + $1)); }, bytes.data(), size);
#else
    for (char &byte : bytes) byte = char(QRandomGenerator::system()->bounded(256));
#endif
    return bytes;
}
const uint8_t *raw(const QByteArray &b) { return reinterpret_cast<const uint8_t *>(b.constData()); }
uint8_t *out(QByteArray &b) { return reinterpret_cast<uint8_t *>(b.data()); }
QByteArray derive(const QByteArray &data, const QByteArray &key)
{
    return QMessageAuthenticationCode::hash("Velix relay v1/" + data, key, QCryptographicHash::Sha256);
}
}

struct RelayChannel::Cipher {
    bool host, ready = false;
    QByteArray key, challenge = randomBytes(24);
    crypto_aead_ctx tx{}, rx{};
    ~Cipher() {
        crypto_wipe(&tx, sizeof(tx));
        crypto_wipe(&rx, sizeof(rx));
        crypto_wipe(key.data(), key.size());
    }
};

QString RelayChannel::newSecret() { return RemoteAccess::generate(); }
bool RelayChannel::validSecret(const QString &secret) { return RemoteAccess::valid(secret); }

QString RelayChannel::registration(const QString &secret)
{
    return QString::fromLatin1(derive("register", QByteArray::fromHex(secret.toLatin1())).toHex());
}

QString RelayChannel::deviceId(const QString &secret)
{
    return QString::fromLatin1(QCryptographicHash::hash(registration(secret).toLatin1(), QCryptographicHash::Sha256)
                                   .toHex().left(24));
}

bool RelayChannel::validEndpoint(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasQuery() && !url.hasFragment()
        && (url.scheme() == "https" || (url.scheme() == "http" && QHostAddress(url.host()).isLoopback()));
}

RelayChannel::RelayChannel(QObject *parent, const QString &secret, bool host) : QObject(parent)
{
    connect(&m_socket, &QWebSocket::disconnected, this, &RelayChannel::disconnected);
    if (secret.isEmpty()) {
        connect(&m_socket, &QWebSocket::connected, this, &RelayChannel::connected);
        connect(&m_socket, &QWebSocket::textMessageReceived, this, &RelayChannel::textMessageReceived);
        connect(&m_socket, &QWebSocket::binaryMessageReceived, this, &RelayChannel::binaryMessageReceived);
        return;
    }
#ifndef __EMSCRIPTEN__
    m_socket.setMaxAllowedIncomingMessageSize(host ? 4 * 1024 * 1024 : 32 * 1024 * 1024);
#endif
    m_cipher = std::make_unique<Cipher>();
    m_cipher->host = host;
    m_cipher->key = QByteArray::fromHex(secret.toLatin1());
    connect(&m_socket, &QWebSocket::connected, this, [this] {
        if (m_cipher->host) m_socket.sendBinaryMessage(m_cipher->challenge);
    });
    connect(&m_socket, &QWebSocket::binaryMessageReceived, this, &RelayChannel::receive);
    connect(&m_socket, &QWebSocket::textMessageReceived, this, [this] { abort(); });
}

RelayChannel::~RelayChannel() { m_socket.disconnect(this); }

void RelayChannel::receive(const QByteArray &bytes)
{
    auto &c = *m_cipher;
    if (!c.ready) {
        if (bytes.size() != 24 || c.key.size() != 32) { abort(); return; }
        if (!c.host) m_socket.sendBinaryMessage(c.challenge);
        // 两端各提供一个随机挑战，按方向隔离密钥。每条消息由 Monocypher 顺序认证并换钥。
        const auto context = c.host ? c.challenge + bytes : bytes + c.challenge;
        auto up = derive("viewer/" + context, c.key);
        auto down = derive("host/" + context, c.key);
        crypto_aead_init_x(&c.tx, raw(c.host ? down : up), raw(c.challenge));
        crypto_aead_init_x(&c.rx, raw(c.host ? up : down), raw(bytes));
        crypto_wipe(up.data(), up.size());
        crypto_wipe(down.data(), down.size());
        c.ready = true;
        emit connected();
        return;
    }
    if (bytes.size() < 17) { abort(); return; }
    QByteArray data(bytes.size() - 16, Qt::Uninitialized);
    if (crypto_aead_read(&c.rx, out(data), raw(bytes), nullptr, 0, raw(bytes) + 16, data.size()) != 0) {
        abort();
        return;
    }
    if (data[0] == 't') emit textMessageReceived(QString::fromUtf8(data.constData() + 1, data.size() - 1));
    else if (data[0] == 'b') emit binaryMessageReceived(data.mid(1));
    else abort();
}

void RelayChannel::send(const QByteArray &data)
{
    if (!m_cipher->ready || m_socket.bytesToWrite() > 16 * 1024 * 1024) { abort(); return; }
    QByteArray packet(data.size() + 16, Qt::Uninitialized);
    crypto_aead_write(&m_cipher->tx, out(packet) + 16, out(packet), nullptr, 0, raw(data), data.size());
    m_socket.sendBinaryMessage(packet);
}
void RelayChannel::sendTextMessage(const QString &text)
{
    if (m_cipher) send('t' + text.toUtf8());
    else m_socket.sendTextMessage(text);
}
void RelayChannel::sendBinaryMessage(const QByteArray &bytes)
{
    if (m_cipher) send('b' + bytes);
    else m_socket.sendBinaryMessage(bytes);
}

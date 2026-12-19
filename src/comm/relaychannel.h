#pragma once
#include <QObject>
#include <QHostAddress>
#include <QWebSocket>
#include <memory>

// 普通连接直接转发。中转连接只在加密握手完成后交付消息。
class RelayChannel final : public QObject
{
    Q_OBJECT
public:
    explicit RelayChannel(QObject *parent, const QString &secret = {}, bool host = false);
    ~RelayChannel() override;
    static QString newSecret();
    static QString registration(const QString &secret);
    static QString deviceId(const QString &secret);
    static bool validEndpoint(const QUrl &url);
    static bool validSecret(const QString &secret);
    void open(const QUrl &url) { m_socket.open(url); }
    void open(const QNetworkRequest &req) { m_socket.open(req); }
    auto state() const { return m_socket.state(); }
    auto closeCode() const { return m_socket.closeCode(); }
    auto closeReason() const { return m_socket.closeReason(); }
    auto peerAddress() const { return m_socket.peerAddress(); }
    auto bytesToWrite() const { return m_socket.bytesToWrite(); }
    void close(QWebSocketProtocol::CloseCode code = QWebSocketProtocol::CloseCodeNormal) { m_socket.close(code); }
    void abort() { m_socket.abort(); }
    void sendTextMessage(const QString &text);
    void sendBinaryMessage(const QByteArray &bytes);
signals:
    void connected();
    void disconnected();
    void textMessageReceived(const QString &text);
    void binaryMessageReceived(const QByteArray &bytes);
private:
    struct Cipher;
    void receive(const QByteArray &bytes);
    void send(const QByteArray &bytes);
    std::unique_ptr<Cipher> m_cipher;
    QWebSocket m_socket;
};

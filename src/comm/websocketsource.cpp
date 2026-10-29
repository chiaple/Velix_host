#include "comm/websocketsource.h"

#include <QWebSocket>

WebSocketSource::WebSocketSource(QObject *parent)
    : DataSource(parent)
    , m_socket(new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this))
{
    connect(m_socket, &QWebSocket::connected, this, [this] {
        m_wasOpen = true;
        emit opened();
    });
    connect(m_socket, &QWebSocket::disconnected, this, [this] {
        if (m_wasOpen) {
            m_wasOpen = false;
            emit closed();
        }
    });
    connect(m_socket, &QWebSocket::textMessageReceived, this, [this](const QString &message) {
        QByteArray data = message.toUtf8();
        if (!data.endsWith('\n'))
            data.append('\n');
        emit bytesReceived(data);
    });
    connect(m_socket, &QWebSocket::binaryMessageReceived, this, &DataSource::bytesReceived);
    connect(m_socket, &QWebSocket::stateChanged, this, &DataSource::connectingChanged);
    auto onError = [this](QAbstractSocket::SocketError) {
        emit errorOccurred(tr("WebSocket %1：%2").arg(m_url, m_socket->errorString()));
    };
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    connect(m_socket, &QWebSocket::errorOccurred, this, onError);
#else
    // Qt 6.5 以前这个信号叫 error，跟取错误码的 error() 函数重名，要用 qOverload 指明是带参数的那个
    connect(m_socket, qOverload<QAbstractSocket::SocketError>(&QWebSocket::error), this, onError);
#endif
}

void WebSocketSource::open(const QString &url, bool sendAsText)
{
    close();
    m_url = url;
    m_sendAsText = sendAsText;
    emit notice(tr("正在连接 %1…").arg(url));
    m_socket->open(QUrl(url));
}

void WebSocketSource::close()
{
    if (m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->close();
}

bool WebSocketSource::isOpen() const
{
    return m_socket->state() == QAbstractSocket::ConnectedState;
}

bool WebSocketSource::isConnecting() const
{
    return m_socket->state() == QAbstractSocket::HostLookupState
           || m_socket->state() == QAbstractSocket::ConnectingState;
}

qint64 WebSocketSource::write(const QByteArray &data)
{
    if (!isOpen())
        return -1;
    return m_sendAsText ? m_socket->sendTextMessage(QString::fromUtf8(data)) : m_socket->sendBinaryMessage(data);
}

QString WebSocketSource::description() const
{
    return tr("WebSocket %1").arg(m_url);
}

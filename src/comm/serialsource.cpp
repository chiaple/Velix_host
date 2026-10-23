#include "comm/serialsource.h"

SerialSource::SerialSource(QObject *parent)
    : DataSource(parent)
    , m_port(new QSerialPort(this))
{
    // 串口收到数据时 QSerialPort 发出 readyRead，相当于固件里的串口接收中断回调
    connect(m_port, &QSerialPort::readyRead, this, &SerialSource::onReadyRead);
    connect(m_port, &QSerialPort::errorOccurred, this, &SerialSource::onError);
}

bool SerialSource::open(const QString &portName, qint32 baudRate)
{
    close();

    // 8N1、无流控，绝大多数单片机串口的默认配置
    m_port->setPortName(portName);
    m_port->setBaudRate(baudRate);
    m_port->setDataBits(QSerialPort::Data8);
    m_port->setParity(QSerialPort::NoParity);
    m_port->setStopBits(QSerialPort::OneStop);
    m_port->setFlowControl(QSerialPort::NoFlowControl);

    if (!m_port->open(QIODevice::ReadWrite)) {
        emit errorOccurred(tr("打开 %1 失败：%2").arg(portName, m_port->errorString()));
        return false;
    }

    emit opened();
    return true;
}

void SerialSource::close()
{
    if (!m_port->isOpen())
        return;

    m_port->close();
    emit closed();
}

bool SerialSource::isOpen() const
{
    return m_port->isOpen();
}

qint64 SerialSource::write(const QByteArray &data)
{
    return m_port->isOpen() ? m_port->write(data) : -1;
}

QString SerialSource::description() const
{
    return QStringLiteral("%1 @ %2").arg(m_port->portName()).arg(m_port->baudRate());
}

void SerialSource::onReadyRead()
{
    emit bytesReceived(m_port->readAll());
}

void SerialSource::onError(QSerialPort::SerialPortError error)
{
    // 打开失败已经在 open() 里报过了，这里只管已经打开之后出的错
    if (error == QSerialPort::NoError || !m_port->isOpen())
        return;

    emit errorOccurred(tr("串口错误：%1").arg(m_port->errorString()));

    // ResourceError 一般是 USB 线被拔了，端口已经不存在，只能关掉
    if (error == QSerialPort::ResourceError)
        close();
}

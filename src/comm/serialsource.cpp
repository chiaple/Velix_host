#include "comm/serialsource.h"

SerialSource::SerialSource(QObject *parent)
    : DataSource(parent)
    , m_port(new QSerialPort(this))
{
    // 串口收到数据时 QSerialPort 发出 readyRead，相当于固件里的串口接收中断回调
    connect(m_port, &QSerialPort::readyRead, this, &SerialSource::onReadyRead);
    connect(m_port, &QSerialPort::errorOccurred, this, &SerialSource::onError);
}

bool SerialSource::open(const QString &portName, qint32 baudRate, const SerialOptions &options)
{
    close();

    // 默认 8N1、无流控，绝大多数单片机串口都是这样；要别的在「串口设置」里改
    m_options = options;
    m_port->setPortName(portName);
    m_port->setBaudRate(baudRate);
    m_port->setDataBits(options.dataBits);
    m_port->setParity(options.parity);
    m_port->setStopBits(options.stopBits);
    m_port->setFlowControl(options.flowControl);

    if (!m_port->open(QIODevice::ReadWrite)) {
        emit errorOccurred(tr("打开 %1 失败：%2").arg(portName, m_port->errorString()));
        return false;
    }

    emit opened();
    return true;
}

bool SerialSource::setOptions(const SerialOptions &options)
{
    m_options = options;
    if (!m_port->isOpen())
        return true;
    // QSerialPort 打开着也能改，当场生效
    return m_port->setDataBits(options.dataBits) && m_port->setParity(options.parity)
           && m_port->setStopBits(options.stopBits) && m_port->setFlowControl(options.flowControl);
}

bool SerialSource::setDtr(bool on)
{
    return m_port->isOpen() && m_port->setDataTerminalReady(on);
}

bool SerialSource::setRts(bool on)
{
    if (!m_port->isOpen() || m_port->flowControl() == QSerialPort::HardwareControl)
        return false;
    return m_port->setRequestToSend(on);
}

bool SerialSource::dtr() const
{
    return m_port->isOpen() && m_port->isDataTerminalReady();
}

bool SerialSource::rts() const
{
    return m_port->isOpen() && m_port->isRequestToSend();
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
    return QStringLiteral("%1 @ %2 %3").arg(m_port->portName()).arg(m_port->baudRate()).arg(m_options.summary());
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

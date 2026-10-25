#include "comm/serialsource.h"

// 浏览器版(WebAssembly)的 SerialSource：Qt 网页版没有串口模块，先什么都不做，
// 打开时报一句"暂不支持"，界面照常能用(「测试数据」不走串口)。
// 以后要在浏览器里接串口，就在这里改用浏览器的 Web Serial 接口(只有 Chrome / Edge 支持)。
// 桌面版编译的是 serialsource.cpp，两个文件二选一，由 CMakeLists.txt 决定

SerialSource::SerialSource(QObject *parent)
    : DataSource(parent)
{
}

bool SerialSource::open(const QString &, qint32, const SerialOptions &options)
{
    m_options = options;
    emit errorOccurred(tr("浏览器版暂不支持串口，可以先把连接方式换成「测试数据」看效果"));
    return false;
}

bool SerialSource::setOptions(const SerialOptions &options)
{
    m_options = options;
    return true;
}

bool SerialSource::setDtr(bool)
{
    return false;
}

bool SerialSource::setRts(bool)
{
    return false;
}

bool SerialSource::dtr() const
{
    return false;
}

bool SerialSource::rts() const
{
    return false;
}

void SerialSource::close()
{
}

bool SerialSource::isOpen() const
{
    return false;
}

qint64 SerialSource::write(const QByteArray &)
{
    return -1;
}

QString SerialSource::description() const
{
    return {};
}

void SerialSource::onReadyRead()
{
}

void SerialSource::onError(QSerialPort::SerialPortError)
{
}

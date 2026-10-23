#pragma once

#include <QObject>
#include <QSerialPort>

// 串口连接：只管打开、关闭、收发字节，不认识任何界面控件。
// 以后的协议解析(JustFloat 波形、命令应答)都接在 bytesReceived 信号后面
class SerialLink : public QObject
{
    Q_OBJECT

public:
    explicit SerialLink(QObject *parent = nullptr);

    bool open(const QString &portName, qint32 baudRate);
    void close();
    bool isOpen() const;
    QString portName() const;

signals:
    // 信号只声明不实现，moc 会自动生成；用 emit 发出
    void opened();
    void closed();
    void errorOccurred(const QString &message);
    void bytesReceived(const QByteArray &data);

private:
    void onReadyRead();
    void onError(QSerialPort::SerialPortError error);

    QSerialPort *m_port = nullptr;
};

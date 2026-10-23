#pragma once

#include <QSerialPort>

#include "comm/datasource.h"

// 串口数据源
class SerialSource : public DataSource
{
    Q_OBJECT

public:
    explicit SerialSource(QObject *parent = nullptr);

    bool open(const QString &portName, qint32 baudRate);

    // override：声明"这是在实现基类的虚函数"，名字或参数写错时编译器会报错
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void onReadyRead();
    void onError(QSerialPort::SerialPortError error);

    QSerialPort *m_port = nullptr;
};

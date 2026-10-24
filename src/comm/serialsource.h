#pragma once

#include <QSerialPort>

#include "comm/datasource.h"
#include "comm/serialoptions.h"

// 串口数据源
class SerialSource : public DataSource
{
    Q_OBJECT

public:
    explicit SerialSource(QObject *parent = nullptr);

    bool open(const QString &portName, qint32 baudRate, const SerialOptions &options = {});

    // 改数据位、校验、停止位、流控。已经打开的串口当场生效，没打开的下次打开时用
    bool setOptions(const SerialOptions &options);
    SerialOptions options() const { return m_options; }

    // DTR / RTS 两根控制线：手动拉高(true)或拉低。只有打开着才能改，失败返回 false
    // (硬件流控时 RTS 归串口自己管，不能手动改)
    bool setDtr(bool on);
    bool setRts(bool on);
    bool dtr() const;
    bool rts() const;

    // override：声明"这是在实现基类的虚函数"，名字或参数写错时编译器会报错
    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void onReadyRead();
    void onError(QSerialPort::SerialPortError error);

    QSerialPort *m_port = nullptr;
    SerialOptions m_options;
};

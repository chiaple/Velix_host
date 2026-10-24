#pragma once

#include <QJsonObject>
#include <QSerialPort>
#include <QString>

// 串口除了波特率以外的参数：数据位、校验、停止位、流控。
// 默认 8N1、无流控，绝大多数单片机串口都是这样；接 PLC、仪表这类设备时可能要 8E1、7E1 之类。
//
// DTR / RTS 不放在这里：打开串口时不去动它们(保持系统默认)，免得板子的复位脚接在这两根线上，
// 一连接就被复位。要手动拉高拉低在「串口设置」里点开关，当场生效(SerialSource::setDtr / setRts)
struct SerialOptions
{
    QSerialPort::DataBits dataBits = QSerialPort::Data8;
    QSerialPort::Parity parity = QSerialPort::NoParity;
    QSerialPort::StopBits stopBits = QSerialPort::OneStop;
    QSerialPort::FlowControl flowControl = QSerialPort::NoFlowControl;

    // 一句话说明，状态栏和提示里用："8N1"、"7E2 · RTS/CTS"
    QString summary() const;

    // 存进设置。读的时候不认识的值用默认的
    QJsonObject toJson() const;
    static SerialOptions fromJson(const QJsonObject &json);

    bool operator==(const SerialOptions &other) const
    {
        return dataBits == other.dataBits && parity == other.parity && stopBits == other.stopBits
               && flowControl == other.flowControl;
    }
};

#include "comm/serialoptions.h"

namespace {

QChar parityLetter(QSerialPort::Parity parity)
{
    switch (parity) {
    case QSerialPort::EvenParity:
        return QLatin1Char('E');
    case QSerialPort::OddParity:
        return QLatin1Char('O');
    case QSerialPort::SpaceParity:
        return QLatin1Char('S');
    case QSerialPort::MarkParity:
        return QLatin1Char('M');
    default:
        return QLatin1Char('N');
    }
}

} // namespace

QString SerialOptions::summary() const
{
    // 8N1 这种写法：数据位 + 校验字母 + 停止位
    const QString stop = stopBits == QSerialPort::OneAndHalfStop ? QStringLiteral("1.5")
                         : stopBits == QSerialPort::TwoStop     ? QStringLiteral("2")
                                                                 : QStringLiteral("1");
    QString text = QString::number(int(dataBits)) + parityLetter(parity) + stop;
    if (flowControl == QSerialPort::HardwareControl)
        text += QStringLiteral(" · RTS/CTS");
    else if (flowControl == QSerialPort::SoftwareControl)
        text += QStringLiteral(" · XON/XOFF");
    return text;
}

QJsonObject SerialOptions::toJson() const
{
    return {{"dataBits", int(dataBits)},
            {"parity", QString(parityLetter(parity))},
            {"stopBits", stopBits == QSerialPort::OneAndHalfStop ? 15 : int(stopBits)},
            {"flowControl", flowControl == QSerialPort::HardwareControl   ? QStringLiteral("rtscts")
                            : flowControl == QSerialPort::SoftwareControl ? QStringLiteral("xonxoff")
                                                                          : QStringLiteral("none")}};
}

SerialOptions SerialOptions::fromJson(const QJsonObject &json)
{
    SerialOptions options;
    const int bits = json.value("dataBits").toInt(8);
    if (bits >= 5 && bits <= 8)
        options.dataBits = QSerialPort::DataBits(bits);

    const QString parity = json.value("parity").toString();
    if (parity == QLatin1String("E"))
        options.parity = QSerialPort::EvenParity;
    else if (parity == QLatin1String("O"))
        options.parity = QSerialPort::OddParity;
    else if (parity == QLatin1String("S"))
        options.parity = QSerialPort::SpaceParity;
    else if (parity == QLatin1String("M"))
        options.parity = QSerialPort::MarkParity;

    const int stop = json.value("stopBits").toInt(1);
    if (stop == 2)
        options.stopBits = QSerialPort::TwoStop;
    else if (stop == 15)  // 1.5 位存成 15，免得存小数
        options.stopBits = QSerialPort::OneAndHalfStop;

    const QString flow = json.value("flowControl").toString();
    if (flow == QLatin1String("rtscts"))
        options.flowControl = QSerialPort::HardwareControl;
    else if (flow == QLatin1String("xonxoff"))
        options.flowControl = QSerialPort::SoftwareControl;
    return options;
}

// 串口参数(数据位、校验、停止位、流控)的说明文字和存取
#include <QTest>

#include "comm/serialoptions.h"

class TestSerialOptions : public QObject
{
    Q_OBJECT

private slots:
    void summary();
    void saveAndLoad();
    void unknownValuesUseDefaults();
};

void TestSerialOptions::summary()
{
    SerialOptions options;
    QCOMPARE(options.summary(), QString("8N1"));  // 默认

    options.dataBits = QSerialPort::Data7;
    options.parity = QSerialPort::EvenParity;
    options.stopBits = QSerialPort::TwoStop;
    options.flowControl = QSerialPort::HardwareControl;
    QCOMPARE(options.summary(), QString("7E2 · RTS/CTS"));

    options.parity = QSerialPort::OddParity;
    options.stopBits = QSerialPort::OneAndHalfStop;
    options.flowControl = QSerialPort::SoftwareControl;
    QCOMPARE(options.summary(), QString("7O1.5 · XON/XOFF"));
}

void TestSerialOptions::saveAndLoad()
{
    SerialOptions options;
    options.dataBits = QSerialPort::Data7;
    options.parity = QSerialPort::MarkParity;
    options.stopBits = QSerialPort::OneAndHalfStop;
    options.flowControl = QSerialPort::SoftwareControl;
    QVERIFY(SerialOptions::fromJson(options.toJson()) == options);

    QVERIFY(SerialOptions::fromJson(SerialOptions().toJson()) == SerialOptions());
}

// 手改坏了、或者以后新版本写的值：认不出来就用默认，不至于打不开串口
void TestSerialOptions::unknownValuesUseDefaults()
{
    const SerialOptions options = SerialOptions::fromJson(
        {{"dataBits", 12}, {"parity", "X"}, {"stopBits", 3}, {"flowControl", "magic"}});
    QVERIFY(options == SerialOptions());
    QVERIFY(SerialOptions::fromJson({}) == SerialOptions());
}

QTEST_GUILESS_MAIN(TestSerialOptions)
#include "tst_serialoptions.moc"

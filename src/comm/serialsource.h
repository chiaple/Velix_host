#pragma once

#include <QString>
#include <memory>
class PacedStream;

#include "comm/datasource.h"
#include "comm/serialoptions.h"

class QThread;

// 串口数据源
//
// 串口在单独的线程里读(见 serialsource.cpp 里的 SerialWorker)：界面卡住(画图、拖动、弹对话框)时
// 照样一收到就读走，攒在内存里排队交给界面。原来在界面线程里读，界面卡上一两百毫秒，
// 系统给串口留的缓冲(USB 虚拟串口只有几 KB)就满了，后面的字节直接被丢掉，
// 一行说明行少了中间一截，跟下一行拼在一起，就成了乱码的通道名、错位的波形帧。
// 对外的用法不变：open / close / write 照常直接调，收到的字节照常从 bytesReceived 出来(在界面线程)
class SerialSource : public DataSource
{
    Q_OBJECT

public:
    explicit SerialSource(QObject *parent = nullptr);
    ~SerialSource() override;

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
    void startPaced(std::shared_ptr<PacedStream> stream);
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    QThread *m_thread = nullptr;
    QObject *m_worker = nullptr;  // SerialWorker，住在 m_thread 里，串口只在那个线程里碰
    SerialOptions m_options;
    QString m_portName;
    qint32 m_baudRate = 0;
    bool m_open = false;
    // 第几次打开：关了以后还在路上的字节(上一次连接的)不交出去，免得混进下一次连接
    quint64 m_session = 0;
};

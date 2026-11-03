#pragma once

#include <QObject>

// 数据源接口：串口、TCP、UDP、CAN 都是"一条能收发字节的通道"。
// 上层(协议解析、界面)只认这个接口，不关心字节具体从哪来。
//
// 这是一个抽象类：带 "= 0" 的是纯虚函数，基类不实现，每个子类必须自己实现。
// 怎么打开各不相同(串口要端口和波特率，TCP 要地址和端口)，所以 open 不放在接口里，由子类各自提供
class DataSource : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;  // 直接沿用 QObject 的构造函数

    virtual void close() = 0;  // 连着就断开；还在连就放弃
    virtual bool isOpen() const = 0;
    // 正在连接：已经开始连了，还没连上(TCP、SSH、MQTT 这些要等对方回应的，要几秒)。
    // 这时候也不能再连别的，不然两边都连上就乱了。串口、UDP 这种马上就打开的，默认一直是 false
    virtual bool isConnecting() const { return false; }
    virtual qint64 write(const QByteArray &data) = 0;

    // 给人看的描述，比如 "cu.usbserial-110 @ 2000000"
    virtual QString description() const = 0;

    // 命令行切到终端模式、或者终端窗口改了大小时告诉数据源。大多数数据源用不着(串口只管收发字节)，
    // 默认什么都不做；SSH 要靠它告诉服务器"这边是能清屏、有颜色的终端，多少行多少列"。
    // virtual 但不是纯虚函数：子类想管就重写，不想管就不用写
    virtual void setTerminal(bool enabled, int rows, int cols)
    {
        Q_UNUSED(enabled)
        Q_UNUSED(rows)
        Q_UNUSED(cols)
    }
    // 终端模式是不是只在连接时生效(SSH：终端类型开 shell 时就定了)。是的话，连着时切换终端模式，
    // 主窗口会问要不要重新连接
    virtual bool terminalFixedAtConnect() const { return false; }

signals:
    void opened();
    void closed();
    void connectingChanged();  // 开始连接、连接结束(连上、失败、取消)时发，界面据此刷新按钮和状态
    void errorOccurred(const QString &message);
    // 不是错误、但值得在命令行里记一笔的事：TCP 服务器有客户端连上 / 断开、蓝牙找到了设备……
    void notice(const QString &message);
    void bytesReceived(const QByteArray &data);
};

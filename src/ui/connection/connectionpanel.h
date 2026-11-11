#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QWidget>

class DataSource;

// 一种连接方式在工具栏上的那一段参数(串口是端口、波特率、⚙；TCP 是地址、端口……)。
// 工具栏最左边的「连接方式」下拉框选哪种，就显示哪种的面板(QStackedWidget 一次只显示一个)。
//
// 每种连接方式 = 一个 DataSource 子类(负责收发字节) + 一个 ConnectionPanel 子类(负责填参数、打开)。
// 主窗口只认这两个基类：加新的连接方式只要写这两个子类，在 MainWindow 里登记一行，别处不用改
class ConnectionPanel : public QWidget
{
    Q_OBJECT

public:
    using QWidget::QWidget;

    virtual QString key() const = 0;    // 存设置用的名字："serial"、"tcpClient"……
    virtual QString title() const = 0;  // 下拉框里显示的："串口"、"TCP 客户端"……
    virtual DataSource *source() const = 0;

    // 按面板上填的参数打开。参数不对返回 false，原因写进 error
    virtual bool open(QString *error) = 0;
    // 连上 / 断开时调：连着的时候不能改参数，把输入框灰掉
    virtual void setConnected(bool connected) = 0;

    // 参数存进设置、导出配置，下次打开还是上次填的
    virtual QJsonObject saveSettings() const = 0;
    virtual void loadSettings(const QJsonObject &settings) = 0;

    // 状态栏、提示里用的一句话说明现在的参数(串口是 "8N1")。没有就返回空
    virtual QString summary() const { return {}; }
    // 工具栏「连接」按钮上跟在连接方式后面的一句话(串口是 "COM3 · 115200"，TCP 是 "192.168.1.10:8080")。
    // 参数都在点开的卡片里改，卡片收起、连接状态变了时主窗口重新读一遍。没有就返回空
    virtual QString brief() const { return {}; }
    // 这次连接会有哪些通道，能事先说清楚的(Modbus：寄存器表)写在这里。
    // 跟上次连的不一样，连上时就当成换了数据源，把上次的通道清掉(不然少了的那些还挂在通道列表里)。
    // 事先不知道的(串口、TCP 这些，设备发什么算什么)返回空
    virtual QString channelLayout() const { return {}; }
    // 设备每一路的地址(Modbus：寄存器 45404 这种)，侧边栏、参数表单独一列显示，跟名字分开。没有就返回空
    virtual QStringList channelAddresses() const { return {}; }

signals:
    void message(const QString &text);  // 要在命令行里提示一句(比如参数没改成功)
    void summaryChanged();              // 参数说明变了，状态栏跟着刷新
};

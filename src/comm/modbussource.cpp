#include "comm/modbussource.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QTimer>

#include <cmath>
#include <cstring>
#include <limits>

#include "comm/serialsource.h"
#include "comm/tcpclientsource.h"

namespace {

// #CH 行里名字不能带逗号、方括号(会被当成分隔符 / 单位)
QString cleanName(QString text)
{
    text.replace(QLatin1Char(','), QLatin1Char(' '));
    text.replace(QLatin1Char('['), QLatin1Char('('));
    text.replace(QLatin1Char(']'), QLatin1Char(')'));
    return text.trimmed();
}

}  // namespace

QJsonObject ModbusConfig::toJson() const
{
    return QJsonObject{
        {"mode", mode == Mode::Tcp ? "tcp" : "rtu"},
        {"port", port},
        {"baudRate", baudRate},
        {"serial", serial.toJson()},
        {"host", host},
        {"tcpPort", tcpPort},
        {"slave", slave},
        {"intervalMs", intervalMs},
        {"timeoutMs", timeoutMs},
        {"points", Modbus::pointsToJson(points)},
    };
}

ModbusConfig ModbusConfig::fromJson(const QJsonObject &json)
{
    ModbusConfig config;
    config.mode = json.value("mode").toString() == QLatin1String("tcp") ? Mode::Tcp : Mode::Rtu;
    config.port = json.value("port").toString();
    config.baudRate = json.value("baudRate").toInt(9600);
    config.serial = SerialOptions::fromJson(json.value("serial").toObject());
    config.host = json.value("host").toString(config.host);
    config.tcpPort = quint16(json.value("tcpPort").toInt(502));
    config.slave = quint8(qBound(0, json.value("slave").toInt(1), 255));
    config.intervalMs = qBound(10, json.value("intervalMs").toInt(100), 3600000);
    config.timeoutMs = qBound(20, json.value("timeoutMs").toInt(500), 60000);
    config.points = Modbus::pointsFromJson(json.value("points").toArray());
    return config;
}

ModbusSource::ModbusSource(QObject *parent)
    : DataSource(parent)
    , m_timeout(new QTimer(this))
    , m_pollTimer(new QTimer(this))
{
    m_timeout->setSingleShot(true);
    m_pollTimer->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this, [this] { finish(nullptr); });
    connect(m_pollTimer, &QTimer::timeout, this, &ModbusSource::startCycle);
}

ModbusSource::~ModbusSource()
{
    if (m_transport)
        m_transport->disconnect(this);
}

bool ModbusSource::open(const ModbusConfig &config, QString *error)
{
    if (config.points.isEmpty()) {
        if (error)
            *error = tr("尚未设置要读取的寄存器：单击「寄存器…」添加");
        return false;
    }
    if (config.mode == ModbusConfig::Mode::Rtu) {
        if (config.port.isEmpty()) {
            if (error)
                *error = tr("请先选择串口");
            return false;
        }
        auto *serial = new SerialSource(this);
        m_config = config;
        attach(serial);
        if (!serial->open(config.port, config.baudRate, config.serial)) {
            m_transport = nullptr;
            serial->deleteLater();
            return false;
        }
        return true;
    }
    auto *tcp = new TcpClientSource(this);
    m_config = config;
    attach(tcp);
    tcp->open(config.host, config.tcpPort);
    emit connectingChanged();
    return true;
}

void ModbusSource::openWithTransport(const ModbusConfig &config, DataSource *transport)
{
    m_config = config;
    attach(transport);
    if (transport->isOpen())
        onOpened();
}

void ModbusSource::attach(DataSource *transport)
{
    if (m_transport) {
        m_transport->disconnect(this);
        m_transport->close();
        if (m_transport->parent() == this)
            m_transport->deleteLater();
    }
    m_transport = transport;
    connect(transport, &DataSource::opened, this, &ModbusSource::onOpened);
    connect(transport, &DataSource::bytesReceived, this, &ModbusSource::onBytes);
    connect(transport, &DataSource::errorOccurred, this, &DataSource::errorOccurred);
    connect(transport, &DataSource::connectingChanged, this, &DataSource::connectingChanged);
    connect(transport, &DataSource::closed, this, [this] {
        m_timeout->stop();
        m_pollTimer->stop();
        m_hasPending = false;
        if (m_open) {
            m_open = false;
            emit closed();
        }
    });
}

void ModbusSource::onOpened()
{
    m_open = true;
    m_blocks = Modbus::planBlocks(m_config.points);
    m_blockErrors.clear();
    m_writes.clear();
    m_hasPending = false;
    m_buffer.clear();
    emit opened();
    // 通道名、单位、采样间隔：跟设备自己发 #CH / #DT 一样
    QStringList names;
    for (const Modbus::Point &point : std::as_const(m_config.points)) {
        const QString name = cleanName(point.name).isEmpty()
                                 ? QStringLiteral("%1 %2").arg(Modbus::functionName(point.function)).arg(point.address)
                                 : cleanName(point.name);
        names << (point.unit.isEmpty() ? name : QStringLiteral("%1[%2]").arg(name, cleanName(point.unit)));
    }
    emit bytesReceived(QStringLiteral("#CH %1\r\n#DT %2ms\r\n").arg(names.join(QLatin1Char(','))).arg(m_config.intervalMs).toUtf8());
    emit notice(tr("Modbus：%1，站号 %2，每 %3 ms 读一轮(%4 个点，%5 次请求)")
                    .arg(description()).arg(m_config.slave).arg(m_config.intervalMs)
                    .arg(m_config.points.size()).arg(m_blocks.size()));
    startCycle();
}

void ModbusSource::close()
{
    m_timeout->stop();
    m_pollTimer->stop();
    m_hasPending = false;
    if (m_transport)
        m_transport->close();
}

bool ModbusSource::isOpen() const
{
    return m_open;
}

bool ModbusSource::isConnecting() const
{
    return m_transport && !m_open && m_transport->isConnecting();
}

QString ModbusSource::description() const
{
    if (m_config.mode == ModbusConfig::Mode::Tcp)
        return tr("Modbus TCP %1:%2").arg(m_config.host).arg(m_config.tcpPort);
    return tr("Modbus RTU %1 @ %2").arg(m_config.port).arg(m_config.baudRate);
}

void ModbusSource::startCycle()
{
    if (!m_open)
        return;
    m_cycleTime.start();
    m_nextBlock = 0;
    m_values = QList<double>(m_config.points.size(), std::numeric_limits<double>::quiet_NaN());
    next();
}

void ModbusSource::next()
{
    if (!m_open || m_hasPending)
        return;
    if (!m_writes.isEmpty()) {
        send(m_writes.takeFirst());
        return;
    }
    if (m_nextBlock < m_blocks.size()) {
        const Modbus::Block &block = m_blocks.at(m_nextBlock);
        Request request;
        request.pdu = Modbus::readRequest(block.function, block.start, block.count);
        request.function = quint8(block.function);
        request.block = m_nextBlock++;
        send(request);
        return;
    }
    if (m_pollTimer->isActive())
        return;  // 这一轮已经交出去了(写命令插在等下一轮的空档里)
    // 一轮读完：所有点打包成一帧 JustFloat(小端 float … + 00 00 80 7F)
    QByteArray frame;
    frame.reserve(m_values.size() * 4 + 4);
    for (double value : std::as_const(m_values)) {
        const float f = float(value);
        char bytes[4];
        std::memcpy(bytes, &f, 4);
        frame.append(bytes, 4);  // x86 / ARM 都是小端
    }
    frame.append("\x00\x00\x80\x7f", 4);
    emit bytesReceived(frame);
    m_pollTimer->start(int(qMax<qint64>(0, m_config.intervalMs - m_cycleTime.elapsed())));
}

void ModbusSource::send(const Request &request)
{
    m_pending = request;
    m_hasPending = true;
    m_buffer.clear();
    QByteArray frame;
    if (m_config.mode == ModbusConfig::Mode::Tcp)
        frame = Modbus::tcpFrame(++m_transaction, m_config.slave, request.pdu);
    else
        frame = Modbus::rtuFrame(m_config.slave, request.pdu);
    m_transport->write(frame);
    m_timeout->start(m_config.timeoutMs);
}

void ModbusSource::onBytes(const QByteArray &data)
{
    if (!m_hasPending)
        return;  // 没在等应答：多出来的字节不要
    m_buffer += data;
    while (!m_buffer.isEmpty()) {
        const Modbus::Response response = m_config.mode == ModbusConfig::Mode::Tcp
                                              ? Modbus::parseTcp(m_buffer, m_transaction, m_pending.function)
                                              : Modbus::parseRtu(m_buffer, m_config.slave, m_pending.function);
        if (response.result == Modbus::Parse::Incomplete)
            return;
        m_buffer.remove(0, response.consumed);
        if (response.result == Modbus::Parse::Bad)
            continue;
        finish(&response);
        return;
    }
}

void ModbusSource::finish(const Modbus::Response *response)
{
    if (!m_hasPending)
        return;
    m_timeout->stop();
    m_hasPending = false;
    const Request request = m_pending;
    m_buffer.clear();

    if (request.block >= 0) {
        const Modbus::Block &block = m_blocks.at(request.block);
        if (!response) {
            reportBlock(request.block, tr("没有应答(超时 %1 ms)").arg(m_config.timeoutMs));
        } else if (response->result == Modbus::Parse::Exception) {
            reportBlock(request.block, Modbus::exceptionText(response->exceptionCode));
        } else {
            for (int index : block.points)
                m_values[index] = Modbus::decode(m_config.points.at(index), block, response->data);
            reportBlock(request.block, QString());
        }
    } else {
        const QString head = QStringLiteral("%1 %2").arg(request.target, request.value);
        if (!response) {
            emit notice(tr("Modbus 写入 %1：没有应答(超时 %2 ms)").arg(request.what).arg(m_config.timeoutMs));
            emit writeResult(QStringLiteral("MODBUS FAIL %1 %2").arg(head, tr("超时")));
        } else if (response->result == Modbus::Parse::Exception) {
            const QString reason = Modbus::exceptionText(response->exceptionCode);
            emit notice(tr("Modbus 写入 %1 失败：%2").arg(request.what, reason));
            emit writeResult(QStringLiteral("MODBUS FAIL %1 %2").arg(head, reason));
        } else {
            emit notice(tr("Modbus 已写入 %1").arg(request.what));
            emit writeResult(QStringLiteral("MODBUS OK %1").arg(head));
        }
    }
    // RTU 两帧之间至少隔 3.5 个字符的时间
    const int gapMs = m_config.mode == ModbusConfig::Mode::Rtu
                          ? qMax(2, int(std::ceil(3.5 * 11 * 1000.0 / qMax(1, m_config.baudRate))))
                          : 0;
    QTimer::singleShot(gapMs, this, &ModbusSource::next);
}

void ModbusSource::reportBlock(int block, const QString &error)
{
    const Modbus::Block &b = m_blocks.at(block);
    const QString range = b.count > 1 ? tr("%1 %2~%3").arg(Modbus::functionName(b.function)).arg(b.start).arg(b.start + b.count - 1)
                                      : tr("%1 %2").arg(Modbus::functionName(b.function)).arg(b.start);
    if (error.isEmpty()) {
        if (m_blockErrors.remove(block))
            emit notice(tr("Modbus 读 %1 恢复正常").arg(range));
        return;
    }
    if (m_blockErrors.value(block) == error)
        return;  // 一直是同一个错误：只提示一次
    m_blockErrors.insert(block, error);
    emit notice(tr("Modbus 读 %1：%2").arg(range, error));
}

qint64 ModbusSource::write(const QByteArray &data)
{
    if (!m_open)
        return -1;
    const QStringList lines = QString::fromUtf8(data).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        QString error;
        if (!queueWrite(line.trimmed(), &error)) {
            emit notice(error);
            emit writeResult(QStringLiteral("MODBUS FAIL %1 %2").arg(line.trimmed(), error));
        }
    }
    next();
    return data.size();
}

bool ModbusSource::queueWrite(const QString &line, QString *error)
{
    static const QRegularExpression pattern(QStringLiteral("^[Ww]\\s+(.+?)\\s+(\\S+)$"));
    const QRegularExpressionMatch match = pattern.match(line);
    bool numberOk = false;
    const double value = match.hasMatch() ? match.captured(2).toDouble(&numberOk) : 0;
    if (!match.hasMatch() || !numberOk) {
        *error = tr("Modbus 连接发的文字当写命令：「W 名字 值」或「W 地址 值」(写保持寄存器)。「%1」看不懂").arg(line);
        return false;
    }
    const QString target = match.captured(1).trimmed();
    Request request;
    request.target = target;
    request.value = match.captured(2);
    for (const Modbus::Point &point : std::as_const(m_config.points)) {
        if (point.name.trimmed() != target)
            continue;
        if (point.function == Modbus::Function::Coils) {
            request.pdu = Modbus::writeSingleCoil(point.address, value != 0);
            request.function = 5;
        } else if (point.function == Modbus::Function::HoldingRegisters) {
            const QList<quint16> registers = Modbus::encode(point, value);
            if (registers.size() == 1) {
                request.pdu = Modbus::writeSingleRegister(point.address, registers.first());
                request.function = 6;
            } else {
                request.pdu = Modbus::writeMultipleRegisters(point.address, registers);
                request.function = 16;
            }
        } else {
            *error = tr("「%1」是%2，只能读不能写").arg(target, Modbus::functionName(point.function));
            return false;
        }
        request.what = tr("%1 = %2").arg(target, match.captured(2));
        m_writes.append(request);
        return true;
    }
    // 不是哪个点的名字：按地址写一个(不用先加进读取列表)。地址两种写法：
    //   Modscan 写法：5 ~ 6 位数字，4 开头是保持寄存器(40001 = 第 0 号)，0 开头是线圈(00001 = 第 0 号)
    //   直接写编号：从 0 开始的保持寄存器编号(以前就是这样，W 99 5 写第 99 号)
    bool addressOk = false;
    int address = target.toInt(&addressOk);
    bool coil = false;
    if (addressOk && (target.size() == 5 || target.size() == 6)
        && (target.startsWith(QLatin1Char('4')) || target.startsWith(QLatin1Char('0')))) {
        coil = target.startsWith(QLatin1Char('0'));
        address = target.mid(1).toInt() - 1;
    }
    if (!addressOk || address < 0 || address > 65535) {
        *error = tr("Modbus：没有叫「%1」的点，也不是地址(保持寄存器写 40001 这种，线圈写 00001 这种)").arg(target);
        return false;
    }
    if (coil) {
        request.pdu = Modbus::writeSingleCoil(address, value != 0);
        request.function = 5;
        request.what = tr("线圈 %1 = %2").arg(target, value != 0 ? QStringLiteral("1") : QStringLiteral("0"));
        m_writes.append(request);
        return true;
    }
    if (value < -32768 || value > 65535 || value != std::floor(value)) {
        *error = tr("Modbus：按地址写一个寄存器，值要是 -32768~65535 的整数(小数、32 位的值先在「寄存器…」里加个点再按名字写)");
        return false;
    }
    request.pdu = Modbus::writeSingleRegister(address, quint16(qint32(value) & 0xFFFF));
    request.function = 6;
    request.what = tr("保持寄存器 %1 = %2").arg(Modbus::modscanName(Modbus::Function::HoldingRegisters, address))
                       .arg(match.captured(2));
    m_writes.append(request);
    return true;
}

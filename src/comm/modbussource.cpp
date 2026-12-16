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
        {"addressBase", addressBase},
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
    config.addressBase = json.value("addressBase").toInt() == 1 ? 1 : 0;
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
            setDeviceState(DeviceState::Disconnected);
            emit closed();
        }
    });
}

void ModbusSource::setDeviceState(DeviceState state)
{
    if (m_deviceState == state)
        return;
    m_deviceState = state;
    emit deviceStateChanged();
}

void ModbusSource::resetStatistics()
{
    m_statistics = {};
    // 清零不打断通信。清零前已经发出的请求仍正常处理，但结果不计入新一轮。
    m_responseClock.invalidate();
}

void ModbusSource::onOpened()
{
    resetStatistics();
    m_open = true;
    m_hasSample = false;
    m_blocks = Modbus::planBlocks(m_config.points);
    m_blockErrors.clear();
    m_checkedPoints = 0;
    m_failedPoints = 0;
    m_pointErrors.clear();
    m_commandError.clear();
    m_writes.clear();
    m_hasPending = false;
    m_buffer.clear();
    m_timeouts = 0;
    setDeviceState(DeviceState::Waiting);
    emit opened();
    // 通道名、单位、采样间隔：跟设备自己发 #CH / #DT 一样
    QStringList names;
    for (const Modbus::Point &point : std::as_const(m_config.points)) {
        const QString name = cleanName(point.name).isEmpty()
                                 ? QStringLiteral("%1 %2").arg(Modbus::functionName(point.function)).arg(point.address + m_config.addressBase)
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
        request.slave = m_config.slave;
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
        if (!m_hasSample && std::isfinite(f))
            m_hasSample = true;
        char bytes[4];
        std::memcpy(bytes, &f, 4);
        frame.append(bytes, 4);  // x86 / ARM 都是小端
    }
    frame.append("\x00\x00\x80\x7f", 4);
    // 首次有效采样之前只更新通信诊断。采集开始后整轮失败仍要保留空白帧。
    if (m_hasSample)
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
        frame = Modbus::tcpFrame(++m_transaction, request.slave, request.pdu);
    else
        frame = Modbus::rtuFrame(request.slave, request.pdu);
    const bool broadcast = request.slave == 0 && request.block < 0;
    m_responseClock.invalidate();
    const auto written = m_transport->write(frame);
    if (written > 0)
        m_statistics.txBytes += written;
    if (written == frame.size()) {
        ++m_statistics.tx;
        if (broadcast)
            ++m_statistics.broadcasts;
        else
            m_responseClock.start();
    }
    if (broadcast) {  // 广播：设备不应答，发出去就算完
        QTimer::singleShot(0, this, [this] {
            Modbus::Response ok;
            ok.result = Modbus::Parse::Ok;
            finish(&ok);
        });
        return;
    }
    m_timeout->start(m_config.timeoutMs);
}

void ModbusSource::onBytes(const QByteArray &data)
{
    if (!m_open) return;
    m_statistics.rxBytes += data.size();  // 传输层实际字节，包含分包、无效报文和其他站的应答
    if (!m_hasPending)
        return;  // 没在等应答：多出来的字节不要
    m_buffer += data;
    while (!m_buffer.isEmpty()) {
        const Modbus::Response response = m_config.mode == ModbusConfig::Mode::Tcp
                                              ? Modbus::parseTcp(m_buffer, m_transaction, m_pending.function)
                                              : Modbus::parseRtu(m_buffer, m_pending.slave, m_pending.function);
        if (response.result == Modbus::Parse::Incomplete)
            return;
        // TCP 事务号匹配后还要核对单元号，避免把其他站的应答当作当前设备在线。
        const bool wrongUnit = m_config.mode == ModbusConfig::Mode::Tcp && quint8(m_buffer.at(6)) != m_pending.slave;
        m_buffer.remove(0, response.consumed);
        if (wrongUnit || response.result == Modbus::Parse::Bad)
            continue;
        finish(&response);
        return;
    }
}

static QString exceptionMessage(int code)
{
    const auto hex = QString::number(code, 16).toUpper().rightJustified(2, QLatin1Char('0'));
    return QStringLiteral("%1 · %2").arg(hex, Modbus::exceptionText(code));
}

void ModbusSource::finish(const Modbus::Response *response)
{
    if (!m_hasPending)
        return;
    m_timeout->stop();
    m_hasPending = false;
    const Request request = m_pending;
    m_buffer.clear();

    // 自动轮询、手动和流程指令共用此处。分包只在完整匹配后计一次应答。
    if (m_responseClock.isValid()) {
        if (response) {
            ++m_statistics.rx;
            if (response->result == Modbus::Parse::Exception)
                ++m_statistics.exceptions;
            const double ms = m_responseClock.nsecsElapsed() / 1e6;
            m_statistics.totalResponseMs += ms;
            m_statistics.maxResponseMs = qMax(m_statistics.maxResponseMs, ms);
        } else {
            ++m_statistics.timeouts;
        }
        m_responseClock.invalidate();
    }

    // 只统计当前站的真实请求。异常应答也表明设备在线，广播的模拟成功不算。
    if (request.slave == m_config.slave && !(request.block < 0 && request.slave == 0)) {
        if (response) {
            m_timeouts = 0;
            setDeviceState(DeviceState::Online);
        } else if (m_timeouts < 3 && ++m_timeouts == 3) {
            setDeviceState(DeviceState::Unresponsive);
        }
    }

    if (request.block >= 0) {
        const Modbus::Block &block = m_blocks.at(request.block);
        if (!response) {
            reportBlock(request.block, tr("没有应答(超时 %1 ms)").arg(m_config.timeoutMs));
        } else if (response->result == Modbus::Parse::Exception) {
            reportBlock(request.block, exceptionMessage(response->exceptionCode));
        } else {
            for (int index : block.points)
                m_values[index] = Modbus::decode(m_config.points.at(index), block, response->data);
            reportBlock(request.block, QString());
        }
    } else {
        const Modbus::CommandRequest &command = request.command;
        using Kind = Modbus::CommandRequest::Kind;
        const QString head = command.kind == Kind::Write ? QStringLiteral("%1 %2").arg(command.target, command.value)
                                                          : command.target;
        const QString verb = command.kind == Kind::Write ? tr("写入") : command.kind == Kind::Read ? tr("读") : tr("发送");
        QString reason;
        if (!response)
            reason = tr("没有应答(超时 %1 ms)").arg(m_config.timeoutMs);
        else if (response->result == Modbus::Parse::Exception)
            reason = exceptionMessage(response->exceptionCode);
        if (request.slave == m_config.slave && request.slave != 0) {
            const QString problem = reason.isEmpty() ? QString() : tr("%1 %2：%3").arg(verb, command.what, reason);
            if (m_commandError != problem) {
                m_commandError = problem;
                emit diagnosticsChanged();
            }
        }
        if (!reason.isEmpty()) {
            emit notice(tr("Modbus %1 %2 失败：%3").arg(verb, command.what, reason));
            emit writeResult(QStringLiteral("MODBUS FAIL %1 %2").arg(head, response ? reason : tr("超时")));
        } else if (command.kind == Kind::Read) {
            const QStringList values = Modbus::decodeRead(command, response->data);
            emit notice(tr("Modbus 读 %1 = %2").arg(command.what, values.join(QStringLiteral(", "))));
            emit writeResult(QStringLiteral("MODBUS READ %1 %2").arg(command.target, values.join(QLatin1Char(' '))));
        } else if (command.kind == Kind::Raw) {
            const QString hex = QString::fromLatin1(response->pdu.toHex(' ').toUpper());
            emit notice(tr("Modbus %1 的应答：%2").arg(command.what, hex));
            emit writeResult(QStringLiteral("MODBUS RAW %1").arg(hex));
        } else {
            emit notice(request.slave == 0 ? tr("Modbus 已广播 %1").arg(command.what) : tr("Modbus 已写入 %1").arg(command.what));
            emit writeResult(QStringLiteral("MODBUS OK %1").arg(head));
        }
    }
    // RTU 两帧之间至少隔 3.5 个字符的时间
    const int gapMs = m_config.mode == ModbusConfig::Mode::Rtu
                          ? qMax(2, int(std::ceil(3.5 * 11 * 1000.0 / qMax(1, m_config.baudRate))))
                          : 0;
    QTimer::singleShot(gapMs, this, &ModbusSource::next);
}

QString ModbusSource::blockRange(int block) const
{
    const auto &b = m_blocks.at(block);
    const int start = b.start + m_config.addressBase;
    const auto name = Modbus::functionName(b.function);
    return b.count > 1 ? tr("%1 %2~%3").arg(name).arg(start).arg(start + b.count - 1)
                       : tr("%1 %2").arg(name).arg(start);
}

QString ModbusSource::diagnosticDetails() const
{
    QStringList lines;
    lines << tr("正常 %1 · 异常 %2 · 待读 %3").arg(m_checkedPoints - m_failedPoints).arg(m_failedPoints)
                                            .arg(pointCount() - m_checkedPoints);
    if (!m_commandError.isEmpty())
        lines << tr("上次指令失败：%1").arg(m_commandError);
    for (int i = 0; i < m_blocks.size(); ++i) {
        if (m_blockErrors.contains(i))
            lines << tr("读取失败 %1：%2").arg(blockRange(i), m_blockErrors.value(i));
    }
    return lines.join(QLatin1Char('\n'));
}

void ModbusSource::reportBlock(int block, const QString &error)
{
    const auto &points = m_blocks.at(block).points;
    const bool firstPass = m_checkedPoints < pointCount();
    if (firstPass)
        m_checkedPoints += int(points.size());
    const auto previous = m_blockErrors.value(block);
    if (previous == error) {
        if (firstPass && (m_checkedPoints == pointCount() || m_failedPoints))
            emit diagnosticsChanged();
        return;
    }

    if (error.isEmpty()) {
        m_blockErrors.remove(block);
        m_failedPoints -= int(points.size());
        for (int index : points)
            m_pointErrors[index].clear();
        if (m_blockErrors.isEmpty())
            m_pointErrors.clear();
    } else {
        m_blockErrors.insert(block, error);
        if (previous.isEmpty())
            m_failedPoints += int(points.size());
        if (m_pointErrors.isEmpty())
            m_pointErrors.resize(pointCount());
        const auto range = blockRange(block);
        const auto detail = tr("读取失败 %1：%2").arg(range, error);
        for (int index : points)
            m_pointErrors[index] = detail;
    }
    emit diagnosticsChanged();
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
    Modbus::CommandRequest command;
    if (!Modbus::parseCommand(line, m_config.points, &command, error, m_config.addressBase))
        return false;
    Request request;
    request.pdu = command.pdu;
    request.function = command.function;
    request.slave = command.slave >= 0 ? quint8(command.slave) : m_config.slave;
    request.command = command;
    m_writes.append(request);
    return true;
}

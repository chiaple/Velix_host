#include "comm/memorysource.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>

#include <algorithm>
#include <cstring>

// ---------------------------------------------------------------------------------------------
// 变量

namespace {
const char *const kTypeKeys[] = {"u8", "i8", "u16", "i16", "u32", "i32", "f32", "f64"};
}

int MemoryVariable::size() const
{
    switch (type) {
    case Type::U8: case Type::I8: return 1;
    case Type::U16: case Type::I16: return 2;
    case Type::U32: case Type::I32: case Type::F32: return 4;
    case Type::F64: return 8;
    }
    return 4;
}

double MemoryVariable::decode(const char *bytes) const
{
    quint64 raw = 0;
    for (int i = 0; i < size(); ++i)
        raw |= quint64(quint8(bytes[i])) << (8 * i);
    double value = 0.0;
    switch (type) {
    case Type::U8: value = double(quint8(raw)); break;
    case Type::I8: value = double(qint8(quint8(raw))); break;
    case Type::U16: value = double(quint16(raw)); break;
    case Type::I16: value = double(qint16(quint16(raw))); break;
    case Type::U32: value = double(quint32(raw)); break;
    case Type::I32: value = double(qint32(quint32(raw))); break;
    case Type::F32: {
        const quint32 bits = quint32(raw);
        float f;
        std::memcpy(&f, &bits, 4);
        value = double(f);
        break;
    }
    case Type::F64: {
        double d;
        std::memcpy(&d, &raw, 8);
        value = d;
        break;
    }
    }
    return value * scale;
}

QString MemoryVariable::typeKey(Type type)
{
    return QString::fromLatin1(kTypeKeys[int(type)]);
}

MemoryVariable::Type MemoryVariable::typeFromKey(const QString &key, Type fallback)
{
    for (int i = 0; i < 8; ++i) {
        if (key == QLatin1String(kTypeKeys[i]))
            return Type(i);
    }
    return fallback;
}

MemoryVariable::Type MemoryVariable::typeForSize(quint64 bytes)
{
    switch (bytes) {
    case 1: return Type::U8;
    case 2: return Type::I16;
    case 8: return Type::F64;
    default: return Type::F32;
    }
}

QJsonObject MemoryConfig::toJson() const
{
    QJsonArray list;
    for (const MemoryVariable &variable : variables) {
        QJsonObject json{{"name", variable.name},
                         {"address", QStringLiteral("0x%1").arg(variable.address, 8, 16, QLatin1Char('0'))},
                         {"type", MemoryVariable::typeKey(variable.type)}};
        if (variable.scale != 1.0)
            json.insert("scale", variable.scale);
        if (!variable.unit.isEmpty())
            json.insert("unit", variable.unit);
        list.append(json);
    }
    QJsonObject json = link.toJson();
    json.remove("controlBlock");
    json.remove("upBuffer");
    json.remove("downBuffer");
    json.insert("elf", elfPath);
    json.insert("variables", list);
    json.insert("intervalMs", intervalMs);
    return json;
}

MemoryConfig MemoryConfig::fromJson(const QJsonObject &json)
{
    MemoryConfig config;
    config.link = RttConfig::fromJson(json);
    config.link.startRtt = false;
    config.elfPath = json.value("elf").toString();
    config.intervalMs = qBound(1, json.value("intervalMs").toInt(10), 60000);
    for (const QJsonValue &value : json.value("variables").toArray()) {
        const QJsonObject object = value.toObject();
        MemoryVariable variable;
        variable.name = object.value("name").toString();
        bool ok = false;
        variable.address = object.value("address").toString().toUInt(&ok, 0);
        if (!ok || variable.name.isEmpty())
            continue;
        variable.type = MemoryVariable::typeFromKey(object.value("type").toString());
        variable.scale = object.value("scale").toDouble(1.0);
        variable.unit = object.value("unit").toString();
        config.variables.append(variable);
    }
    return config;
}

QList<MemoryConfig::Block> MemoryConfig::blocks(int maxGap, int maxSpan) const
{
    QList<int> order;
    for (int i = 0; i < variables.size(); ++i)
        order.append(i);
    std::sort(order.begin(), order.end(), [this](int a, int b) { return variables.at(a).address < variables.at(b).address; });
    QList<Block> result;
    for (const int index : std::as_const(order)) {
        const MemoryVariable &variable = variables.at(index);
        const quint64 end = quint64(variable.address) + quint64(variable.size());
        if (!result.isEmpty()) {
            Block &last = result.last();
            const quint64 lastEnd = quint64(last.address) + quint64(last.size);
            if (variable.address <= lastEnd + quint64(maxGap) && end - last.address <= quint64(maxSpan)) {
                last.size = int(std::max<quint64>(lastEnd, end) - last.address);
                last.variables.append(index);
                continue;
            }
        }
        result.append({variable.address, variable.size(), {index}});
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// 后台线程

MemoryWorker::MemoryWorker(const MemoryConfig &config, std::unique_ptr<RttBackend> backend, QObject *parent)
    : QThread(parent)
    , m_config(config)
    , m_backend(std::move(backend))
{
    m_config.link.startRtt = false;
}

void MemoryWorker::run()
{
    QString error;
    if (!m_backend->start(m_config.link, &error)) {
        m_backend->stop();
        emit failed(error);
        return;
    }
    const QList<MemoryConfig::Block> blocks = m_config.blocks();
    const int count = int(m_config.variables.size());

    // 开头告诉解码器通道名、单位和采样间隔
    QStringList names;
    for (const MemoryVariable &variable : std::as_const(m_config.variables))
        names << (variable.unit.isEmpty() ? variable.name : QStringLiteral("%1[%2]").arg(variable.name, variable.unit));
    names << QCoreApplication::translate("MemorySource", "采样时间") + QStringLiteral("[ms]");
    QByteArray header = "#CH " + names.join(QLatin1Char(',')).toUtf8() + "\n";
    header += "#DT " + QByteArray::number(m_config.intervalMs) + "ms\n";
    emit ready();
    emit dataRead(header);

    QElapsedTimer clock;
    clock.start();
    QElapsedTimer batchClock;
    batchClock.start();
    QByteArray batch;
    QList<float> values(count + 1, 0.0f);
    QByteArray buffer;
    int failures = 0;
    qint64 next = 0;  // 下一次读的时刻(微秒，从开始算)
    const qint64 step = qint64(m_config.intervalMs) * 1000;
    while (!m_stop.loadRelaxed()) {
        const double readAt = double(clock.nsecsElapsed()) / 1e6;
        bool ok = true;
        for (const MemoryConfig::Block &block : blocks) {
            buffer.resize(block.size);
            if (m_backend->readMemory(block.address, buffer.data(), block.size) != block.size) {
                ok = false;
                break;
            }
            for (const int index : block.variables) {
                const MemoryVariable &variable = m_config.variables.at(index);
                values[index] = float(variable.decode(buffer.constData() + (variable.address - block.address)));
            }
        }
        if (!ok) {
            if (++failures >= 3) {  // 连着三次读不到：拔线、断电、芯片复位进了锁死状态
                m_backend->stop();
                emit failed(tr("读芯片内存失败：J-Link 拔掉了、芯片断电，或者地址不在 RAM 里"));
                return;
            }
        } else {
            failures = 0;
            values[count] = float(readAt);
            for (const float value : std::as_const(values)) {
                char raw[4];
                std::memcpy(raw, &value, 4);
                batch.append(raw, 4);
            }
            batch.append("\x00\x00\x80\x7f", 4);
        }
        // 攒 20 ms 交一次：间隔 1 ms 时也不会每帧发一个信号
        if (!batch.isEmpty() && (batchClock.elapsed() >= 20 || m_config.intervalMs >= 20)) {
            emit dataRead(batch);
            batch.clear();
            batchClock.restart();
        }
        next += step;
        const qint64 now = clock.nsecsElapsed() / 1000;
        if (next < now - step * 10)
            next = now;  // 读得太慢、落后太多：不追，从现在接着按间隔读
        if (next > now)
            usleep(quint64(next - now));
    }
    if (!batch.isEmpty())
        emit dataRead(batch);
    m_backend->stop();
}

// ---------------------------------------------------------------------------------------------
// 数据源

MemorySource::MemorySource(QObject *parent)
    : DataSource(parent)
    , m_factory([] { return std::make_unique<JLinkRttBackend>(); })
{
}

MemorySource::~MemorySource()
{
    if (m_worker) {
        m_worker->disconnect(this);
        m_worker->requestStop();
        m_worker->wait(3000);
        delete m_worker;
    }
}

void MemorySource::open(const MemoryConfig &config)
{
    if (m_worker)
        return;
    m_config = config;
    m_worker = new MemoryWorker(config, m_factory(), this);
    connect(m_worker, &MemoryWorker::ready, this, [this] {
        m_open = true;
        emit connectingChanged();
        emit opened();
        emit notice(tr("调试器变量：已连上芯片，每 %1 ms 读 %2 个变量").arg(m_config.intervalMs).arg(m_config.variables.size()));
    });
    connect(m_worker, &MemoryWorker::dataRead, this, &DataSource::bytesReceived);
    connect(m_worker, &MemoryWorker::failed, this, [this](const QString &message) {
        const bool wasOpen = m_open;
        finishWorker();
        emit errorOccurred(message);
        if (wasOpen)
            emit closed();
        else
            emit connectingChanged();
    });
    m_worker->start();
    emit connectingChanged();
}

void MemorySource::finishWorker()
{
    if (!m_worker)
        return;
    m_worker->disconnect(this);
    m_worker->requestStop();
    m_worker->wait(3000);
    m_worker->deleteLater();
    m_worker = nullptr;
    m_open = false;
}

void MemorySource::close()
{
    const bool wasOpen = m_open;
    const bool wasConnecting = m_worker && !m_open;
    finishWorker();
    if (wasOpen)
        emit closed();
    else if (wasConnecting)
        emit connectingChanged();
}

qint64 MemorySource::write(const QByteArray &data)
{
    Q_UNUSED(data)
    emit notice(tr("调试器变量只读内存，不能给芯片发命令"));
    return -1;
}

QString MemorySource::description() const
{
    return tr("调试器变量 %1").arg(m_config.link.device.isEmpty() ? QStringLiteral("Cortex-M") : m_config.link.device);
}

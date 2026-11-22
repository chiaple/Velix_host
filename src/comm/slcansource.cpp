#include "comm/slcansource.h"

#include <QFileInfo>
#include <QStringList>

#include "comm/serialsource.h"

SlcanSource::SlcanSource(QObject *parent)
    : DataSource(parent), m_serial(new SerialSource(this))
{
    connect(m_serial, &DataSource::bytesReceived, this, [this](const QByteArray &data) {
        const QByteArray out = m_decoder.feed(data);
        if (!out.isEmpty())
            emit bytesReceived(out);
    });
    connect(m_serial, &DataSource::closed, this, &DataSource::closed);
    connect(m_serial, &DataSource::errorOccurred, this, &DataSource::errorOccurred);
    connect(m_serial, &DataSource::notice, this, &DataSource::notice);
}

SlcanSource::~SlcanSource() = default;

bool SlcanSource::open(const Config &config, QString *error)
{
    m_config = config;
    m_dbc.reset();
    if (!config.dbcPath.isEmpty()) {
        auto dbc = std::make_shared<Dbc>();
        QString dbcError;
        if (!dbc->load(config.dbcPath, &dbcError)) {
            if (error)
                *error = tr("读不了 .dbc：%1").arg(dbcError);
            return false;
        }
        m_dbc = dbc;
    }
    m_decoder.setDatabase(m_dbc);
    m_decoder.setShowFrames(config.showFrames);
    m_decoder.setLayer(CanProtocols::layerFromKey(config.layer));
    const QByteArray bitrate = Can::bitrateCommand(config.bitrateKbps);
    if (bitrate.isEmpty()) {
        if (error)
            *error = tr("CAN 波特率 %1 kbps 不是 SLCAN 支持的(10、20、50、100、125、250、500、800、1000)")
                         .arg(config.bitrateKbps);
        return false;
    }
    if (!m_serial->open(config.port, config.serialBaud)) {
        if (error)
            *error = tr("打不开串口 %1").arg(config.port);
        return false;
    }
    // 先关一次(上次没关好的话打不开)，设波特率，打开(只听：L)
    m_serial->write(QByteArray("\rC\r") + bitrate + (config.listenOnly ? "L\r" : "O\r"));
    emit opened();
    const QByteArray start = m_decoder.start();
    if (!start.isEmpty())
        emit bytesReceived(start);
    emit notice(m_dbc ? tr("CAN %1 kbps%2，.dbc：%3(%4 条报文、%5 个信号)")
                            .arg(config.bitrateKbps)
                            .arg(config.listenOnly ? tr("，只听") : QString())
                            .arg(QFileInfo(config.dbcPath).fileName())
                            .arg(m_dbc->messages().size())
                            .arg(m_dbc->channels().size())
                      : tr("CAN %1 kbps%2，没选 .dbc：每帧一行显示在命令行")
                            .arg(config.bitrateKbps)
                            .arg(config.listenOnly ? tr("，只听") : QString()));
    return true;
}

void SlcanSource::close()
{
    if (m_serial->isOpen())
        m_serial->write("C\r");  // 关通道：适配器不再往总线上应答
    m_serial->close();
}

bool SlcanSource::isOpen() const
{
    return m_serial->isOpen();
}

QByteArray SlcanSource::encodeLines(const QByteArray &text, QStringList *errors)
{
    QByteArray out;
    for (const QByteArray &raw : text.split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty())
            continue;
        QString error;
        const std::optional<Can::Frame> frame = Can::parseText(line, &error);
        if (!frame) {
            if (errors)
                errors->append(tr("「%1」：%2").arg(line, error));
            continue;
        }
        out += Can::toSlcan(*frame);
    }
    return out;
}

qint64 SlcanSource::write(const QByteArray &data)
{
    if (m_config.listenOnly) {
        emit errorOccurred(tr("CAN 开的是只听模式，不能发"));
        return -1;
    }
    QStringList errors;
    const QByteArray slcan = encodeLines(data, &errors);
    for (const QString &error : std::as_const(errors))
        emit errorOccurred(error);
    if (slcan.isEmpty())
        return errors.isEmpty() ? 0 : -1;
    return m_serial->write(slcan) < 0 ? -1 : data.size();
}

QString SlcanSource::description() const
{
    return tr("CAN %1 · %2 kbps").arg(m_config.port).arg(m_config.bitrateKbps);
}

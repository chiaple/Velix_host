#include "comm/canbussource.h"

#include <QCanBus>
#include <QCanBusDevice>
#include <QCanBusFrame>
#include <QFileInfo>

QJsonObject CanBusSource::Config::toJson() const
{
    return {{"plugin", plugin},       {"interface", interfaceName}, {"bitrate", bitrateKbps},
            {"canFd", canFd},         {"dataBitrate", dataBitrateKbps}, {"listenOnly", listenOnly},
            {"dbc", dbcPath},         {"showFrames", showFrames},   {"layer", layer}};
}

CanBusSource::Config CanBusSource::Config::fromJson(const QJsonObject &json)
{
    Config config;
    config.plugin = json.value("plugin").toString();
    config.interfaceName = json.value("interface").toString();
    config.bitrateKbps = json.value("bitrate").toInt(500);
    config.canFd = json.value("canFd").toBool(false);
    config.dataBitrateKbps = json.value("dataBitrate").toInt(2000);
    config.listenOnly = json.value("listenOnly").toBool(false);
    config.dbcPath = json.value("dbc").toString();
    config.showFrames = json.value("showFrames").toBool(false);
    config.layer = json.value("layer").toString(QStringLiteral("none"));
    return config;
}

CanBusSource::CanBusSource(QObject *parent)
    : DataSource(parent)
{
}

CanBusSource::~CanBusSource()
{
    if (m_device) {
        m_device->disconnect(this);
        m_device->disconnectDevice();
        delete m_device;
    }
}

QStringList CanBusSource::plugins()
{
    return QCanBus::instance()->plugins();
}

QStringList CanBusSource::interfaces(const QString &plugin)
{
    QStringList names;
    if (plugin.isEmpty())
        return names;
    for (const QCanBusDeviceInfo &info : QCanBus::instance()->availableDevices(plugin))
        names << info.name();
    return names;
}

bool CanBusSource::open(const Config &config, QString *error)
{
    close();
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

    QString createError;
    QCanBusDevice *device = QCanBus::instance()->createDevice(config.plugin, config.interfaceName, &createError);
    if (!device) {
        if (error)
            *error = tr("打不开 CAN 卡(%1 / %2)：%3").arg(config.plugin, config.interfaceName,
                                                          createError.isEmpty() ? tr("驱动没装好？") : createError);
        return false;
    }
    m_device = device;
    device->setParent(this);
    device->setConfigurationParameter(QCanBusDevice::BitRateKey, config.bitrateKbps * 1000);
    if (config.canFd) {
        device->setConfigurationParameter(QCanBusDevice::CanFdKey, true);
        device->setConfigurationParameter(QCanBusDevice::DataBitRateKey, config.dataBitrateKbps * 1000);
    }
    device->setConfigurationParameter(QCanBusDevice::ReceiveOwnKey, false);
    connect(device, &QCanBusDevice::framesReceived, this, &CanBusSource::readFrames);
    connect(device, &QCanBusDevice::errorOccurred, this, [this](QCanBusDevice::CanBusError code) {
        if (!m_device || code == QCanBusDevice::NoError)
            return;
        emit errorOccurred(tr("CAN 卡出错：%1").arg(m_device->errorString()));
    });
    connect(device, &QCanBusDevice::stateChanged, this, [this](QCanBusDevice::CanBusDeviceState state) {
        if (state == QCanBusDevice::ConnectedState && m_connecting) {
            m_connecting = false;
            emit connectingChanged();
            emit opened();
            const QByteArray start = m_decoder.start();
            if (!start.isEmpty())
                emit bytesReceived(start);
            emit notice(tr("CAN 卡 %1 / %2 · %3 kbps%4%5")
                            .arg(m_config.plugin, m_config.interfaceName)
                            .arg(m_config.bitrateKbps)
                            .arg(m_config.canFd ? tr(" · CAN FD 数据段 %1 kbps").arg(m_config.dataBitrateKbps) : QString())
                            .arg(m_dbc ? tr(" · .dbc：%1").arg(QFileInfo(m_config.dbcPath).fileName()) : QString()));
        } else if (state == QCanBusDevice::UnconnectedState) {
            const bool wasConnecting = m_connecting;
            m_connecting = false;
            if (wasConnecting)
                emit connectingChanged();
            else
                emit closed();
        }
    });
    m_connecting = true;
    emit connectingChanged();
    if (!device->connectDevice()) {
        const QString reason = device->errorString();
        m_connecting = false;
        device->disconnect(this);
        device->deleteLater();
        m_device = nullptr;
        emit connectingChanged();
        if (error)
            *error = tr("连不上 CAN 卡(%1 / %2)：%3").arg(config.plugin, config.interfaceName, reason);
        return false;
    }
    return true;
}

void CanBusSource::readFrames()
{
    if (!m_device)
        return;
    QByteArray out;
    for (const QCanBusFrame &raw : m_device->readAllFrames()) {
        if (raw.frameType() != QCanBusFrame::DataFrame && raw.frameType() != QCanBusFrame::RemoteRequestFrame)
            continue;  // 错误帧、未知帧不显示(错误由 errorOccurred 报)
        Can::Frame frame;
        frame.id = raw.frameId();
        frame.extended = raw.hasExtendedFrameFormat();
        frame.remote = raw.frameType() == QCanBusFrame::RemoteRequestFrame;
        frame.data = raw.payload();
        out += m_decoder.feedFrame(frame);
    }
    if (!out.isEmpty())
        emit bytesReceived(out);
}

void CanBusSource::close()
{
    m_connecting = false;
    if (!m_device)
        return;
    QCanBusDevice *device = m_device;
    m_device = nullptr;
    device->disconnect(this);
    const bool wasConnected = device->state() == QCanBusDevice::ConnectedState;
    device->disconnectDevice();
    device->deleteLater();
    if (wasConnected)
        emit closed();
    else
        emit connectingChanged();
}

bool CanBusSource::isOpen() const
{
    return m_device && m_device->state() == QCanBusDevice::ConnectedState;
}

qint64 CanBusSource::write(const QByteArray &data)
{
    if (!isOpen())
        return -1;
    if (m_config.listenOnly) {
        emit errorOccurred(tr("CAN 开的是只听模式，不能发"));
        return -1;
    }
    int sent = 0;
    for (const QByteArray &raw : data.split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty())
            continue;
        QString error;
        const std::optional<Can::Frame> frame = Can::parseText(line, &error);
        if (!frame) {
            emit errorOccurred(tr("「%1」：%2").arg(line, error));
            continue;
        }
        QCanBusFrame out(frame->remote ? QCanBusFrame::RemoteRequestFrame : QCanBusFrame::DataFrame);
        out.setFrameId(frame->id);
        out.setExtendedFrameFormat(frame->extended);
        if (!frame->remote)
            out.setPayload(frame->data);
        out.setFlexibleDataRateFormat(m_config.canFd && frame->data.size() > 8);
        if (!m_device->writeFrame(out)) {
            emit errorOccurred(tr("发不出去「%1」：%2").arg(line, m_device->errorString()));
            continue;
        }
        ++sent;
    }
    return sent > 0 ? data.size() : -1;
}

QString CanBusSource::description() const
{
    return tr("CAN %1 / %2 · %3 kbps").arg(m_config.plugin, m_config.interfaceName).arg(m_config.bitrateKbps);
}

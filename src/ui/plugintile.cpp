#include "ui/plugintile.h"

#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/settingsformdialog.h"
#include "ui/theme.h"
#include "velix/velixplugin.h"

// 插件看到的上位机：读数据中心、发命令(交给控件的 commandRequested，跟按钮控件发命令一样)、取主题颜色
class PluginHost : public VelixHost
{
public:
    PluginHost(ChannelStore *store, PluginTile *tile)
        : m_store(store), m_tile(tile)
    {
    }

    int channelCount() const override { return m_store->count(); }
    QString channelName(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).name : QString();
    }
    QString channelUnit(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).unit : QString();
    }
    QColor channelColor(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).color : QColor();
    }
    double latestValue(int channel) const override
    {
        return valid(channel) ? double(m_store->latestValue(channel)) : std::nan("");
    }
    int findChannel(const QString &name) const override { return m_store->findChannel(name); }
    void sendCommand(const QByteArray &data) override { emit m_tile->commandRequested(data); }
    QColor themeColor(const QString &name) const override { return Theme::color(name); }

    qint64 totalFrames() const override { return m_store->totalFrames(); }
    qint64 firstBufferedFrame() const override { return m_store->totalFrames() - m_store->bufferedFrames(); }
    double valueAt(int channel, qint64 frame) const override
    {
        return valid(channel) ? double(m_store->valueAt(channel, frame)) : std::nan("");
    }
    int readSamples(int channel, qint64 firstFrame, int count, float *out) const override
    {
        if (!out || count <= 0)
            return 0;
        std::fill(out, out + count, std::numeric_limits<float>::quiet_NaN());
        if (!valid(channel))
            return 0;
        // 跟缓冲区的交集一次拷出来，不逐帧查
        const qint64 total = m_store->totalFrames();
        const qint64 oldest = total - m_store->bufferedFrames();
        const qint64 from = std::max(firstFrame, oldest);
        const qint64 to = std::min(firstFrame + count, total);
        if (from >= to)
            return 0;
        float *write = out + (from - firstFrame);
        m_store->channel(channel).samples.forEach(qsizetype(from - oldest), qsizetype(to - from),
                                                   [&write](float value) { *write++ = value; });
        return int(to - from);
    }
    VelixFrameRange visibleFrames() const override
    {
        if (!m_tile->m_window)
            return {};
        const TimeWindow::Range range = m_tile->m_window->currentRange();
        return {range.firstFrameNumber, qint64(range.count)};
    }
    bool isPaused() const override { return m_tile->m_window && m_tile->m_window->isPaused(); }
    double frameIntervalUs() const override { return m_tile->m_window ? m_tile->m_window->frameIntervalUs() : 0.0; }
    double timeOfFrame(double frame) const override { return m_tile->m_window ? m_tile->m_window->timeOfFrame(frame) : 0.0; }
    bool isConnected() const override { return m_tile->m_connected; }
    QString connectionDescription() const override { return m_tile->m_connectionDescription; }

    QString title() const override { return m_tile->title(); }
    void setTitle(const QString &title) override { m_tile->setTitle(title); }
    void setAspectRatio(double ratio) override
    {
        m_tile->setAspectLock(ratio);
        if (ratio > 0)
            emit m_tile->aspectRatioRequested(ratio);
    }
    double chromeOpacity() const override { return m_tile->chromeOpacity(); }
    void setChromeIdle(bool idle) override { m_tile->setChromeIdle(idle); }

private:
    bool valid(int channel) const { return channel >= 0 && channel < m_store->count(); }
    ChannelStore *m_store;
    PluginTile *m_tile;
};

PluginTile::PluginTile(const QString &title, VelixTilePlugin *plugin, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent), m_plugin(plugin), m_host(new PluginHost(store, this)), m_store(store), m_window(window)
{
    m_seenFrames = store->totalFrames();  // 控件建出来之前的数据不算「新来的」，要的话自己读
    m_widget = plugin->createWidget(m_host, this);
    if (m_widget) {
        setContent(m_widget);
        if (m_widget->hasSettings() || hasSettingsForm())
            enableSettings();
    }
    if (!receivesNotifications())
        return;  // 第 1 版的插件没有这些通知函数，调了会崩
    m_frameTimer = new QTimer(this);
    m_frameTimer->setInterval(16);
    connect(m_frameTimer, &QTimer::timeout, this, &PluginTile::checkNewFrames);
    m_frameTimer->start();
    connect(store, &ChannelStore::dataCleared, this, [this] {
        m_seenFrames = m_store->totalFrames();
        m_widget->dataCleared();
    });
    connect(store, &ChannelStore::channelsChanged, this, [this] { m_widget->channelsChanged(); });
    if (window)
        connect(window, &TimeWindow::changed, this, [this] { m_widget->timeWindowChanged(); });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this] { m_widget->themeChanged(); });
    placeOverlays();  // 名称默认怎么显示要问插件(虚函数)：子类建好以后再摆一次
}

bool PluginTile::receivesNotifications() const
{
    return m_widget && m_plugin->apiVersion() >= 2;
}

void PluginTile::checkNewFrames()
{
    if (!receivesNotifications())
        return;
    const qint64 total = m_store->totalFrames();
    if (total < m_seenFrames)  // 清空了(dataCleared 还没到)：从头算
        m_seenFrames = 0;
    if (total == m_seenFrames)
        return;
    const qint64 first = std::max(m_seenFrames, total - qint64(m_store->bufferedFrames()));
    m_seenFrames = total;
    if (first < total)
        m_widget->framesAppended(first, total - first);
}

void PluginTile::setConnectionState(const QJsonObject &state)
{
    const bool connected = state.value(QStringLiteral("connected")).toBool();
    const bool changed = connected != m_connected;
    m_connected = connected;
    m_connectionDescription = state.value(QStringLiteral("description")).toString();
    if (changed && receivesNotifications())
        m_widget->connectionChanged(connected);
}

void PluginTile::deliverText(const QString &line)
{
    if (receivesNotifications())
        m_widget->textReceived(line);
}

void PluginTile::deliverBytes(const QByteArray &data)
{
    if (receivesNotifications())
        m_widget->bytesReceived(data);
}

PluginTile::~PluginTile()
{
    delete m_widget;  // 先删插件的控件(它还拿着 host)，再删 host
    m_widget = nullptr;
    delete m_host;
}

QString PluginTile::typeName() const
{
    return typePrefix() + m_plugin->type();
}

QSize PluginTile::defaultGridSize() const
{
    return m_plugin->defaultGridSize();
}

// 下面这些第 1 版的插件没有：不问它，用基类的
QSize PluginTile::minimumGridSize() const
{
    return m_plugin->apiVersion() >= 2 ? m_plugin->minimumGridSize() : Tile::minimumGridSize();
}

Tile::ChromeMode PluginTile::defaultTitleMode() const
{
    if (m_plugin->apiVersion() < 2)
        return Tile::defaultTitleMode();
    switch (m_plugin->defaultTitleDisplay()) {
    case VelixTitleDisplay::Hover: return ChromeMode::Hover;
    case VelixTitleDisplay::Never: return ChromeMode::Never;
    case VelixTitleDisplay::Always: break;
    }
    return ChromeMode::Always;
}

bool PluginTile::titleModeConfigurable() const
{
    return m_plugin->apiVersion() < 2 || m_plugin->titleDisplayConfigurable();
}

void PluginTile::chromeOpacityChanged(double opacity)
{
    if (receivesNotifications())
        m_widget->chromeOpacityChanged(opacity);
}

void PluginTile::titleChanged(const QString &title)
{
    if (receivesNotifications())
        m_widget->titleChanged(title);
}

void PluginTile::fillContextMenu(QMenu *menu)
{
    if (receivesNotifications())
        m_widget->fillContextMenu(menu);
}

QJsonObject PluginTile::saveSettings() const
{
    return m_widget ? m_widget->saveSettings() : QJsonObject();
}

void PluginTile::loadSettings(const QJsonObject &settings)
{
    if (m_widget)
        m_widget->loadSettings(settings);
}

bool PluginTile::hasSettingsForm() const
{
    return receivesNotifications() && !m_widget->settingsForm().isEmpty();
}

// 插件列了设置项：按清单生成设置窗口(跟内置控件的一样)；没列的话插件自己的窗口
void PluginTile::openSettings()
{
    if (!m_widget)
        return;
    if (!hasSettingsForm()) {
        m_widget->openSettings();
        return;
    }
    QStringList channels;
    for (int i = 0; i < m_store->count(); ++i)
        channels.append(m_store->channel(i).name);
    SettingsFormDialog dialog(tr("%1 设置").arg(title()), m_widget->settingsForm(), m_widget->saveSettings(), channels, this);
    QPointer<VelixTileWidget> widget = m_widget;
    dialog.setChecker([widget](const QJsonObject &values) { return widget ? widget->checkSettings(values) : QString(); });
    if (dialog.exec() == QDialog::Accepted && m_widget)
        m_widget->loadSettings(dialog.values());
}

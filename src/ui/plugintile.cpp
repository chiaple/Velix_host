#include "ui/plugintile.h"

#include "ui/channellistmodel.h"

#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QPointer>
#include <QSaveFile>
#include <QScreen>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "data/commandstore.h"
#include "data/filestore.h"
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

    void requestFrames(bool on) override
    {
        m_tile->m_wantsFrames = on;
        m_tile->updateFrameTimer();
    }

    QStringList variableNames() const override
    {
        return m_tile->m_automation ? m_tile->m_automation->variables().keys() : QStringList();
    }
    QString variable(const QString &name) const override
    {
        return m_tile->m_automation ? m_tile->m_automation->variables().value(name) : QString();
    }
    bool setVariable(const QString &name, const QString &value) override
    {
        Automation::AutomationStore *automation = m_tile->m_automation;
        if (!automation || !automation->variables().contains(name))
            return false;
        automation->share(name);  // 跟滑条绑定变量一样：变成共享的，流程读得到、重启也在
        if (!automation->setSharedValue(name, value))
            return false;
        m_tile->notifyVariableChanges();
        return true;
    }

    QStringList commandNames() const override
    {
        QStringList names;
        if (CommandStore *commands = m_tile->m_commands)
            for (int i = 0; i < commands->count(); ++i)
                names << commands->at(i).name;
        return names;
    }
    bool sendStoredCommand(const QString &name) override
    {
        CommandStore *commands = m_tile->m_commands;
        if (!commands)
            return false;
        for (int i = 0; i < commands->count(); ++i) {
            if (commands->at(i).name != name)
                continue;
            bool ok = false;
            const QByteArray payload = commands->at(i).payload(&ok);
            if (!ok)
                return false;
            emit m_tile->commandRequested(payload);  // 跟按钮控件发指令同一条路：遵守流程运行期间手动发送的设置
            return true;
        }
        return false;
    }

    QStringList flowNames() const override
    {
        QStringList names;
        if (m_tile->m_automation)
            for (const Automation::Flow &flow : m_tile->m_automation->flows())
                names << flow.name;
        return names;
    }
    bool runFlow(const QString &name) override
    {
        if (!m_tile->m_automation)
            return false;
        for (const Automation::Flow &flow : m_tile->m_automation->flows()) {
            if (flow.name == name) {
                emit m_tile->flowRequested(flow.id);
                return true;
            }
        }
        return false;
    }
    void stopFlow() override { emit m_tile->flowStopRequested(); }
    QString runningFlow() const override { return m_tile->m_runningFlow; }

    QStringList fileNames() const override
    {
        QStringList names;
        if (FileStore *files = m_tile->m_files)
            for (int i = 0; i < files->count(); ++i)
                names << files->at(i).name;
        return names;
    }
    QString filePath(const QString &name) const override
    {
        FileStore *files = m_tile->m_files;
        const int index = files ? files->find(name, FileStore::Match::Name) : -1;
        if (index < 0)
            return {};
        const QString path = files->at(index).path;
        return QFileInfo::exists(path) ? path : QString();
    }
    bool saveFile(const QString &fileName, const QByteArray &data, QString *error) override
    {
        auto fail = [error](const QString &message) {
            if (error)
                *error = message;
            return false;
        };
        FileStore *files = m_tile->m_files;
        if (!files || m_tile->m_fileFolder.isEmpty())
            return fail(PluginTile::tr("文件区不可用"));
        if (fileName.isEmpty() || fileName.contains(QLatin1Char('/')) || fileName.contains(QLatin1Char('\\'))
            || fileName.startsWith(QLatin1Char('.')))
            return fail(PluginTile::tr("文件名「%1」无效").arg(fileName));
        const QDir folder(QDir(m_tile->m_fileFolder).filePath(m_tile->m_plugin->type()));
        if (!QDir().mkpath(folder.path()))
            return fail(PluginTile::tr("无法创建文件夹：%1").arg(QDir::toNativeSeparators(folder.path())));
        const QString path = folder.filePath(fileName);
        int index = -1;
        for (int i = 0; i < files->count(); ++i)
            if (files->at(i).name == fileName)
                index = i;
        if (index >= 0 && QFileInfo(files->at(index).path) != QFileInfo(path))
            return fail(PluginTile::tr("文件区里已有同名的文件「%1」").arg(fileName));
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
            return fail(PluginTile::tr("无法写入 %1：%2").arg(QDir::toNativeSeparators(path), file.errorString()));
        if (index < 0) {
            FileEntry entry;
            entry.name = fileName;
            entry.path = path;
            files->add(entry);
        }
        return true;
    }

    void showMessage(const QString &text, bool error) override { emit m_tile->messageRequested(text, error); }
    void log(const QString &text) override { emit m_tile->logRequested(text); }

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

bool PluginTile::usesVersion3() const
{
    return m_widget && m_plugin->apiVersion() >= 3;
}

void PluginTile::setServices(CommandStore *commands, Automation::AutomationStore *automation, FileStore *files,
                             const QString &fileFolder)
{
    m_commands = commands;
    m_automation = automation;
    m_files = files;
    m_fileFolder = fileFolder;
    if (!usesVersion3())
        return;  // 第 3 版以前的插件没有这些通知函数
    if (automation) {
        m_variableValues = automation->variables();
        connect(automation, &Automation::AutomationStore::changed, this, &PluginTile::notifyVariableChanges);
        connect(automation, &Automation::AutomationStore::keptValueChanged, this, &PluginTile::notifyVariableChanges);
    }
    if (commands)
        connect(commands, &CommandStore::changed, this, [this] { m_widget->commandsChanged(); });
    if (files)
        connect(files, &FileStore::changed, this, [this] { m_widget->filesChanged(); });
    setAcceptDrops(m_widget->acceptsChannelDrop());
}

// 变量的值跟上次通知时比，变了的逐个通知
void PluginTile::notifyVariableChanges()
{
    if (!usesVersion3() || !m_automation)
        return;
    const QMap<QString, QString> now = m_automation->variables();
    const QMap<QString, QString> before = std::exchange(m_variableValues, now);
    for (auto it = now.constBegin(); it != now.constEnd(); ++it) {
        if (before.value(it.key()) != it.value() || !before.contains(it.key()))
            m_widget->variableChanged(it.key(), it.value());
    }
}

void PluginTile::setRunningFlow(const QString &name)
{
    if (name == m_runningFlow)
        return;
    m_runningFlow = name;
    if (usesVersion3())
        m_widget->flowStateChanged(name);
}

// 显示刷新：插件要了、控件看得见时按屏幕刷新率调 displayFrame
void PluginTile::updateFrameTimer()
{
    const bool run = m_wantsFrames && usesVersion3() && isVisible();
    if (!run) {
        if (m_displayTimer)
            m_displayTimer->stop();
        return;
    }
    if (!m_displayTimer) {
        m_displayTimer = new QTimer(this);
        m_displayTimer->setTimerType(Qt::PreciseTimer);
        connect(m_displayTimer, &QTimer::timeout, this, &PluginTile::deliverDisplayFrame);
    }
    const QScreen *screen = this->screen() ? this->screen() : QGuiApplication::primaryScreen();
    const double rate = screen && screen->refreshRate() > 1 ? screen->refreshRate() : 60.0;
    m_displayTimer->setInterval(qMax(1, int(1000.0 / rate)));
    if (!m_displayTimer->isActive())
        m_displayTimer->start();
}

void PluginTile::deliverDisplayFrame()
{
    if (m_wantsFrames && usesVersion3())
        m_widget->displayFrame();
}

void PluginTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    updateFrameTimer();
}

void PluginTile::hideEvent(QHideEvent *event)
{
    Tile::hideEvent(event);
    updateFrameTimer();
}

// 从侧边栏「通道」拖来的通道(拖的数据是通道名，见 ChannelListModel::mimeData)

void PluginTile::dragEnterEvent(QDragEnterEvent *event)
{
    if (usesVersion3() && m_widget->acceptsChannelDrop() && event->mimeData()->hasFormat(ChannelListModel::channelMimeType()))
        event->acceptProposedAction();
    else
        Tile::dragEnterEvent(event);
}

void PluginTile::dropEvent(QDropEvent *event)
{
    if (!usesVersion3() || !m_widget->acceptsChannelDrop() || !event->mimeData()->hasFormat(ChannelListModel::channelMimeType())) {
        Tile::dropEvent(event);
        return;
    }
    const int channel = m_store->findChannel(QString::fromUtf8(event->mimeData()->data(ChannelListModel::channelMimeType())));
    if (channel < 0)
        return;
    event->acceptProposedAction();
    // 放下以后再交给插件：拖放的事件循环结束前别让插件弹窗、重建界面
    QPointer<VelixTileWidget> widget = m_widget;
    QTimer::singleShot(0, this, [widget, channel] {
        if (widget)
            widget->channelDropped(channel);
    });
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

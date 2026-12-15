// MainWindow 的通道发送部分：把一个通道的值按模板或指令发给下位机(通道列表右键「配置通道发送…」)。
// 从 mainwindow.cpp 分出来，免得一个文件几千行
#include "ui/mainwindow.h"
#include "ui/ambientrenderer.h"
#include "ui/connectionpopover.h"
#include "ui/glowfader.h"
#include "comm/replaysource.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QLineEdit>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QMenu>
#include <QMouseEvent>
#include <QFileDialog>
#include <QSaveFile>
#include <QIcon>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QProgressDialog>
#include "comm/appupdater.h"
#include <QPushButton>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionToolBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWindow>
#include <QUuid>
#include <cmath>
#include <optional>
#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "automation/flowrunner.h"
#include "automation/rule.h"
#include "comm/updatechecker.h"
#include "comm/customprotocol.h"
#include "comm/customprotocolstore.h"
#include "comm/modbussource.h"
#include "comm/modbuscommand.h"
#include "comm/filetransfer.h"
#include "comm/datasource.h"
#include "comm/recording.h"
#include "data/channelstore.h"
#include "data/channelsender.h"
#include "comm/csvsource.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/safeconfigfile.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/terminalscreen.h"
#include "data/timewindow.h"
#include "data/frametime.h"
#include "ui/appearancedialog.h"
#include "ui/settingsdialog.h"
#include "ui/shortcutdialog.h"
#include "ui/imageeffects.h"
#include "ui/macwindow.h"
#include "ui/winwindow.h"
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/connection/modbuspanel.h"
#include "ui/connection/rttpanel.h"
#include "ui/connection/mqttpanel.h"
#include "ui/connection/networkpanels.h"
#include "ui/connection/replaypanel.h"
#include "ui/connection/csvpanel.h"
#include "ui/matcheditor.h"
#include "ui/shortcuts.h"
#include "ui/waveformview.h"
#include "ui/connection/serialpanel.h"
#include "ui/connection/simulatedpanel.h"
#include "ui/connection/websocketpanel.h"
#include "ui/connection/sshpanel.h"
#include "ui/consoletile.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/sidebar.h"
#include "ui/soundplayer.h"
#include "ui/theme.h"
#include "ui/workspace.h"
#include "ui/helptext.h"
#include "ui/logsettings.h"
#include "data/applog.h"
#include <algorithm>
#include <memory>
#include <utility>

ChannelSender *MainWindow::channelSenderFor(const QString &id) const
{
    return m_channelSenders.value(id.isEmpty() ? QStringLiteral("default") : id, nullptr);
}

void MainWindow::saveChannelSendProfiles()
{
    QSettings().setValue(QStringLiteral("channelSend/profiles"), m_channelSendProfiles);
}

void MainWindow::loadChannelSendProfiles(const QJsonArray &profiles)
{
    if (profiles.isEmpty()) return;
    for (auto it = m_channelSenders.begin(); it != m_channelSenders.end(); ++it) {
        if (it.key() == QLatin1String("default")) continue;
        it.value()->stop();
        it.value()->deleteLater();
    }
    m_channelSenders.clear();
    m_channelSenders.insert(QStringLiteral("default"), m_channelSender);
    m_channelSender->stop();
    m_flowSenders.clear();
    m_channelSendProfiles = profiles;
    for (const QJsonValue &value : profiles) {
        const QJsonObject item = value.toObject();
        const QString id = item.value("id").toString();
        if (id.isEmpty()) continue;
        ChannelSender *sender = id == QLatin1String("default") ? m_channelSender : new ChannelSender(m_store, this);
        if (id != QLatin1String("default")) sender->setCommandStore(m_commands);
        ChannelSender::Config config;
        config.channelName = item.value("channel").toString();
        config.format = item.value("format").toString(config.format);
        config.intervalMs = item.value("intervalMs").toInt(20);
        config.commandId = item.value("commandId").toString();
        config.mode = item.value("mode").toString() == QLatin1String("follow")
                          ? ChannelSender::Config::Mode::FollowData : ChannelSender::Config::Mode::Interval;
        sender->setConfig(config);
        if (id != QLatin1String("default")) {
            sender->setEchoLabel(item.value("name").toString());
            m_channelSenders.insert(id, sender);
            wireChannelSender(sender);
        }
    }
    saveChannelSendProfiles();
}

void MainWindow::wireChannelSender(ChannelSender *sender)
{
    connect(m_functions, &FunctionManager::framesReady, sender, &ChannelSender::onFramesReady);
    connect(sender, &ChannelSender::failed, this, [this](const QString &error) {
        m_console->appendInfo(tr("通道发送已停止：%1").arg(error));
        statusBar()->showMessage(error, 5000);
    });
    connect(sender, &ChannelSender::runningChanged, this, [this, sender](bool running) {
        m_console->appendInfo(running ? tr("通道发送已启动") : tr("通道发送已停止"));
        if (!running) m_flowSenders.remove(sender);
        bool anyRunning = false;
        for (ChannelSender *item : m_channelSenders)
            anyRunning |= item->isRunning();
        m_channelSendLabel->setVisible(anyRunning);
    });
}

void MainWindow::configureChannelSend(int channelIndex)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("通道发送"));
    auto *form = new QFormLayout(&dialog);
    auto *profiles = new QComboBox(&dialog);
    for (const QJsonValue &value : m_channelSendProfiles) {
        const QJsonObject item = value.toObject();
        profiles->addItem(item.value("name").toString(), item.value("id").toString());
    }
    auto *newProfile = new QPushButton(tr("新建"), &dialog);
    auto *renameProfile = new QPushButton(tr("重命名"), &dialog);
    auto *deleteProfile = new QPushButton(tr("删除"), &dialog);
    auto *profileRow = new QHBoxLayout;
    profileRow->addWidget(profiles, 1);
    profileRow->addWidget(newProfile);
    profileRow->addWidget(renameProfile);
    profileRow->addWidget(deleteProfile);
    form->addRow(tr("发送配置"), profileRow);
    auto currentSender = [this, profiles] { return channelSenderFor(profiles->currentData().toString()); };
    auto *channel = new QComboBox(&dialog);
    for (int i = 0; i < m_store->count(); ++i) {
        if (!ChannelSender::isEchoChannelName(m_store->channel(i).name))  // 「… · 已发送」不能再拿来发送
            channel->addItem(m_store->channel(i).name, i);
    }
    if (channelIndex >= 0 && channelIndex < m_store->count())
        channel->setCurrentIndex(channel->findData(channelIndex));
    else
        channel->setCurrentText(m_channelSender->config().channelName);
    auto *interval = new QSpinBox(&dialog);
    interval->setRange(10, 60000);
    interval->setSuffix(tr(" ms"));
    interval->setValue(qBound(10, m_channelSender->config().intervalMs, 60000));
    auto *sendMode = new QComboBox(&dialog);
    sendMode->addItem(tr("跟随通道数据"));
    sendMode->addItem(tr("手动间隔"));
    sendMode->setToolTip(tr("跟随通道数据：每个有效点发送一次\n手动间隔：每隔一段时间取最新的一个点发送"));
    sendMode->setCurrentIndex(m_channelSender->config().mode == ChannelSender::Config::Mode::FollowData ? 0 : 1);
    interval->setToolTip(tr("最短发送间隔"));
    connect(sendMode, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
            [interval, sendMode](int) { interval->setVisible(sendMode->currentIndex() == 1); });
    auto *format = new QLineEdit(m_channelSender->config().format, &dialog);
    format->setPlaceholderText(QStringLiteral("SET,{value}\\n"));
    format->setToolTip(tr("{value} 是通道值，{name} 是通道名；支持 \\n、\\r、\\t。按下位机协议填写。"));
    auto *templateSource = new QComboBox(&dialog);
    templateSource->addItem(tr("自定义模板"));
    templateSource->addItem(tr("预设指令"));
    templateSource->setToolTip(tr("自定义模板：直接写发送的内容\n预设指令：用侧边栏「指令」里的一条指令"));
    auto *preset = new QComboBox(&dialog);
    for (int i = 0; i < m_commands->count(); ++i) {
        const Command &command = m_commands->at(i);
        // 文本指令都列(内容里要有 {value})；十六进制、Modbus 指令要有 ${value} / ${value:类型} 才能填值
        if (command.format == Command::Format::Text || command.hasPlaceholder(QStringLiteral("value")))
            preset->addItem(command.name, command.id);
    }
    const QString savedCommandId = m_channelSender->config().commandId;
    if (!savedCommandId.isEmpty()) {
        int index = preset->findData(savedCommandId);
        if (index < 0) {
            preset->addItem(tr("原预设指令已删除或不能填值"), savedCommandId);
            index = preset->count() - 1;
        }
        preset->setCurrentIndex(index);
        templateSource->setCurrentIndex(1);
    }
    auto *presetNote = new QLabel(tr("文本预设指令的内容需包含 {value}，发送时沿用指令的行尾设置；"
                                     "十六进制指令写 ${value:类型}，例如 AA 55 ${value:i16le*10}，按类型编成字节、自动补校验。"
                                     "修改预设后下次发送即生效。"), &dialog);
    presetNote->setWordWrap(true);
    auto updateTemplateSource = [form, templateSource, preset, format, presetNote] {
        const bool usePreset = templateSource->currentIndex() == 1;
        format->setVisible(!usePreset);
        preset->setVisible(usePreset);
        form->setRowVisible(presetNote, usePreset && HelpText::shown());
    };
    connect(templateSource, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
            [updateTemplateSource](int) { updateTemplateSource(); });
    auto *note = new QLabel(tr("跟随模式逐点发送；手动间隔只取检查时最新的有效点。无有效值时跳过，连接断开后自动停止。\n"
                               "发出去的值记在「通道名 · 已发送」通道里(开始发送时自动出现)，加到示波器里能跟原通道对比。"), &dialog);
    note->setWordWrap(true);
    HelpText::attach(note);
    form->addRow(tr("通道"), channel);
    // 方式和间隔、内容来源和内容各放一行：左边选哪种，右边填那一种要的
    auto *modeRow = new QHBoxLayout;
    modeRow->addWidget(sendMode);
    modeRow->addWidget(interval, 1);
    form->addRow(tr("发送方式"), modeRow);
    auto *contentRow = new QHBoxLayout;
    contentRow->addWidget(templateSource);
    contentRow->addWidget(format, 1);
    contentRow->addWidget(preset, 1);
    form->addRow(tr("发送内容"), contentRow);
    form->addRow(presetNote);
    form->addRow(note);
    updateTemplateSource();
    interval->setVisible(sendMode->currentIndex() == 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    buttons->button(QDialogButtonBox::Close)->setText(tr("关闭"));
    auto *save = buttons->addButton(tr("保存配置"), QDialogButtonBox::ActionRole);
    auto *start = buttons->addButton(tr("开始发送"), QDialogButtonBox::ActionRole);
    auto *once = buttons->addButton(tr("发送一次"), QDialogButtonBox::ActionRole);
    auto *stop = buttons->addButton(tr("停止发送"), QDialogButtonBox::ActionRole);
    stop->setEnabled(m_channelSender->isRunning());
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    auto loadProfile = [=] {
        ChannelSender *sender = currentSender();
        if (!sender) return;
        const ChannelSender::Config config = sender->config();
        // 上一个配置留下的「原通道已不存在」去掉，不然来回切换会越积越多
        for (int i = channel->count() - 1; i >= 0; --i)
            if (channel->itemData(i, Qt::UserRole + 1).isValid())
                channel->removeItem(i);
        int index = channel->findText(config.channelName);
        if (index < 0 && !config.channelName.isEmpty()) {
            channel->addItem(tr("原通道已不存在：%1").arg(config.channelName), -1);
            index = channel->count() - 1;
            channel->setItemData(index, config.channelName, Qt::UserRole + 1);
        }
        if (index >= 0) channel->setCurrentIndex(index);
        interval->setValue(qBound(10, config.intervalMs, 60000));
        sendMode->setCurrentIndex(config.mode == ChannelSender::Config::Mode::FollowData ? 0 : 1);
        format->setText(config.format);
        templateSource->setCurrentIndex(config.commandId.isEmpty() ? 0 : 1);
        int presetIndex = preset->findData(config.commandId);
        if (presetIndex < 0 && !config.commandId.isEmpty()) {
            preset->addItem(tr("原预设指令已删除"), config.commandId);
            presetIndex = preset->count() - 1;
        }
        preset->setCurrentIndex(presetIndex);
        updateTemplateSource();
        stop->setEnabled(sender->isRunning());
        deleteProfile->setEnabled(profiles->currentData().toString() != QLatin1String("default"));
    };
    connect(profiles, &QComboBox::currentIndexChanged, &dialog, [loadProfile](int) { loadProfile(); });
    QString selectedId = QStringLiteral("default");
    bool matchedChannel = false;
    if (channelIndex >= 0 && channelIndex < m_store->count()) {
        const QString name = m_store->channel(channelIndex).name;
        for (const QJsonValue &value : m_channelSendProfiles) {
            const QJsonObject item = value.toObject();
            if (item.value("channel").toString() == name) {
                selectedId = item.value("id").toString();
                matchedChannel = true;
                break;
            }
        }
    }
    profiles->setCurrentIndex(qMax(0, profiles->findData(selectedId)));
    loadProfile();
    if (!matchedChannel && channelIndex >= 0 && channelIndex < m_store->count())
        channel->setCurrentIndex(channel->findData(channelIndex));
    auto saveConfig = [this, &dialog, profiles, currentSender, channel, interval, sendMode, format,
                       templateSource, preset]() -> bool {
        ChannelSender::Config config;
        config.channelName = channel->currentData(Qt::UserRole + 1).toString();
        if (config.channelName.isEmpty()) config.channelName = channel->currentText();
        config.intervalMs = interval->value();
        config.mode = sendMode->currentIndex() == 0 ? ChannelSender::Config::Mode::FollowData
                                                     : ChannelSender::Config::Mode::Interval;
        config.format = format->text();
        if (templateSource->currentIndex() == 1) {
            config.commandId = preset->currentData().toString();
            if (config.commandId.isEmpty() || m_commands->indexOf(config.commandId) < 0) {
                QMessageBox::warning(&dialog, tr("通道发送"), tr("请选择可用的文本预设指令"));
                return false;
            }
        }
        ChannelSender *sender = currentSender();
        if (!sender) return false;
        const auto old = sender->config();
        if (old.channelName != config.channelName || old.intervalMs != config.intervalMs
            || old.format != config.format || old.commandId != config.commandId || old.mode != config.mode)
            sender->stop();
        sender->setConfig(config);
        const QString id = profiles->currentData().toString();
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            QJsonObject item = m_channelSendProfiles.at(i).toObject();
            if (item.value("id").toString() != id) continue;
            item.insert("channel", config.channelName);
            item.insert("format", config.format);
            item.insert("intervalMs", config.intervalMs);
            item.insert("commandId", config.commandId);
            item.insert("mode", config.mode == ChannelSender::Config::Mode::FollowData ? "follow" : "interval");
            m_channelSendProfiles.replace(i, item);
            break;
        }
        saveChannelSendProfiles();
        if (id != QLatin1String("default")) return true;
        QSettings settings;
        settings.setValue(QStringLiteral("channelSend/name"), config.channelName);
        settings.setValue(QStringLiteral("channelSend/intervalMs"), config.intervalMs);
        settings.setValue(QStringLiteral("channelSend/format"), config.format);
        settings.setValue(QStringLiteral("channelSend/commandId"), config.commandId);
        settings.setValue(QStringLiteral("channelSend/mode"), config.mode == ChannelSender::Config::Mode::FollowData
                                                         ? QStringLiteral("follow") : QStringLiteral("interval"));
        return true;
    };
    connect(newProfile, &QPushButton::clicked, &dialog, [this, &dialog, profiles, currentSender, channel] {
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr("新建发送配置"), tr("名称"),
                                                   QLineEdit::Normal, channel->currentText(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        if (profiles->findText(name) >= 0) {
            QMessageBox::warning(&dialog, tr("通道发送"), tr("已经有同名发送配置"));
            return;
        }
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto *sender = new ChannelSender(m_store, this);
        sender->setCommandStore(m_commands);
        ChannelSender::Config config = currentSender() ? currentSender()->config() : ChannelSender::Config{};
        config.channelName = channel->currentData(Qt::UserRole + 1).toString();
        if (config.channelName.isEmpty()) config.channelName = channel->currentText();
        sender->setConfig(config);
        sender->setEchoLabel(name);
        m_channelSenders.insert(id, sender);
        wireChannelSender(sender);
        m_channelSendProfiles.append(QJsonObject{{"id", id}, {"name", name}, {"channel", config.channelName},
            {"format", config.format}, {"intervalMs", config.intervalMs}, {"commandId", config.commandId},
            {"mode", config.mode == ChannelSender::Config::Mode::FollowData ? "follow" : "interval"}});
        saveChannelSendProfiles();
        profiles->addItem(name, id);
        profiles->setCurrentIndex(profiles->count() - 1);
    });
    connect(renameProfile, &QPushButton::clicked, &dialog, [this, &dialog, profiles, currentSender] {
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr("重命名发送配置"), tr("名称"),
                                                   QLineEdit::Normal, profiles->currentText(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        const int duplicate = profiles->findText(name);
        if (duplicate >= 0 && duplicate != profiles->currentIndex()) {
            QMessageBox::warning(&dialog, tr("通道发送"), tr("已经有同名发送配置"));
            return;
        }
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            QJsonObject item = m_channelSendProfiles.at(i).toObject();
            if (item.value("id").toString() != profiles->currentData().toString()) continue;
            item.insert("name", name);
            m_channelSendProfiles.replace(i, item);
            break;
        }
        profiles->setItemText(profiles->currentIndex(), name);
        if (profiles->currentData().toString() != QLatin1String("default"))
            currentSender()->setEchoLabel(name);
        saveChannelSendProfiles();
    });
    connect(deleteProfile, &QPushButton::clicked, &dialog, [this, profiles, currentSender] {
        const QString id = profiles->currentData().toString();
        if (id == QLatin1String("default")) return;
        ChannelSender *sender = currentSender();
        if (sender) {
            sender->stop();
            sender->removeEchoChannel();  // 它的「… · 配置名 · 已发送」也没用了
            m_flowSenders.remove(sender);
            sender->deleteLater();
        }
        m_channelSenders.remove(id);
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            if (m_channelSendProfiles.at(i).toObject().value("id").toString() == id) {
                m_channelSendProfiles.removeAt(i); break;
            }
        }
        profiles->removeItem(profiles->currentIndex());
        saveChannelSendProfiles();
    });
    auto physicalSource = [this]() -> DataSource * {
        DataSource *source = activeSource();
        return qobject_cast<CsvSource *>(source) || qobject_cast<ReplaySource *>(source) ? nullptr : source;
    };
    connect(save, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig] {
        if (saveConfig()) dialog.accept();
    });
    connect(start, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig, physicalSource, currentSender] {
        if (!confirmManualSend(tr("启动通道发送"))) return;
        if (!saveConfig()) return;
        QString error;
        ChannelSender *sender = currentSender();
        if (!sender->start(physicalSource(), &error))
            QMessageBox::warning(&dialog, tr("通道发送"), error);
        else { m_flowSenders.remove(sender); dialog.accept(); }
    });
    connect(once, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig, physicalSource, currentSender] {
        if (!confirmManualSend(tr("发送一次通道值"))) return;
        if (!saveConfig()) return;
        QString error;
        if (!currentSender()->sendOnce(physicalSource(), &error))
            QMessageBox::warning(&dialog, tr("通道发送"), error.isEmpty() ? tr("当前没有新的有效值") : error);
        else dialog.accept();
    });
    connect(stop, &QPushButton::clicked, &dialog, [this, &dialog, currentSender] {
        ChannelSender *sender = currentSender();
        sender->stop();
        m_flowSenders.remove(sender);
        dialog.accept();
    });
    dialog.exec();
}

namespace {

// 通道对应的 Modbus 测点：按通道地址(Modscan 写法)在读取列表里找
std::optional<Modbus::Point> modbusPointFor(const QList<Modbus::Point> &points, const QString &address)
{
    if (address.isEmpty())
        return std::nullopt;
    for (const Modbus::Point &point : points) {
        if (Modbus::modscanName(point.function, point.address) == address)
            return point;
    }
    return std::nullopt;
}

}  // namespace

bool MainWindow::canWriteModbusChannel(int channelIndex) const
{
    if (!qobject_cast<ModbusSource *>(activeSource()) || channelIndex < 0 || channelIndex >= m_store->count())
        return false;
    for (ConnectionPanel *panel : m_panels) {
        if (auto *modbus = qobject_cast<ModbusPanel *>(panel)) {
            const auto point = modbusPointFor(modbus->points(), m_store->channel(channelIndex).address);
            return point && Modbus::isWritable(*point);
        }
    }
    return false;
}

void MainWindow::writeModbusChannel(int channelIndex)
{
    if (!canWriteModbusChannel(channelIndex))
        return;
    std::optional<Modbus::Point> point;
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        if (auto *modbus = qobject_cast<ModbusPanel *>(panel))
            point = modbusPointFor(modbus->points(), m_store->channel(channelIndex).address);
    }
    if (!point)
        return;
    const ChannelStore::Channel &channel = m_store->channel(channelIndex);
    const QString title = tr("写入 Modbus 测点");
    const QString label = tr("「%1」(%2)写入值：").arg(channel.name, channel.displayAddress());
    QString value;
    bool ok = false;
    if (point->isBit()) {
        const QStringList items = {tr("1(接通)"), tr("0(断开)")};
        const float current = m_store->latestValue(channelIndex);
        const QString chosen = QInputDialog::getItem(this, title, label, items, current == 0.0f ? 1 : 0, false, &ok);
        value = chosen == items.first() ? QStringLiteral("1") : QStringLiteral("0");
    } else {
        const float current = m_store->latestValue(channelIndex);
        const QString initial = std::isfinite(current) ? Modbus::formatValue(double(current)) : QString();
        value = QInputDialog::getText(this, title, label, QLineEdit::Normal, initial, &ok).trimmed();
    }
    if (!ok || value.isEmpty())
        return;
    const QString line = Modbus::writeCommand(*point, value);
    sendManual((line + QLatin1Char('\n')).toUtf8(), line);  // 跟手动发送一样，流程运行中按设置确认
}

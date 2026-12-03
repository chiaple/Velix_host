#include "ui/customtilestudio.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "data/framelog.h"
#include "data/timewindow.h"
#include "ui/customtile.h"
#include "ui/theme.h"
#include "ui/webviewhost.h"

CustomTileStudioDialog::CustomTileStudioDialog(TileExtensionStore *store,
                                               ChannelStore *channels,
                                               Automation::AutomationStore *automation,
                                               const CustomTile::HostContext &hostCtx,
                                               const QString &initialId,
                                               QWidget *parent)
    : QDialog(parent)
    , m_store(store)
    , m_channels(channels)
    , m_automation(automation)
    , m_host(hostCtx)
{
    setWindowTitle(tr("自定义控件开发工作室"));
    resize(1140, 720);
    setMinimumSize(860, 560);

    // ---- 左侧栏：已开发/已导入控件列表 + 目录/导入导出操作 ----
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(220);

    auto *newBtn = new QPushButton(tr("新建"), this);
    auto *newMenu = new QMenu(newBtn);
    newMenu->addAction(tr("环形通道仪表（软件托管）"), this, [this] { createTemplateExtension(QStringLiteral("gauge"), false); });
    newMenu->addAction(tr("多通道面板 + 历史曲线（软件托管）"), this, [this] { createTemplateExtension(QStringLiteral("dashboard"), false); });
    newMenu->addAction(tr("极简空白画布（软件托管）"), this, [this] { createTemplateExtension(QStringLiteral("blank"), false); });
    newMenu->addSeparator();
    newMenu->addAction(tr("外部目录新建项目（VS Code 热监听）…"), this, [this] { createTemplateExtension(QStringLiteral("gauge"), true); });
    newBtn->setMenu(newMenu);

    auto *dirBtn = new QPushButton(tr("目录"), this);
    auto *dirMenu = new QMenu(dirBtn);
    dirMenu->addAction(tr("绑定外部开发目录（热监听）…"), this, &CustomTileStudioDialog::linkExternalFolder);
    dirMenu->addAction(tr("从外部目录导入（由软件托管）…"), this, &CustomTileStudioDialog::importExternalFolderManaged);
    dirMenu->addSeparator();
    dirMenu->addAction(tr("生成 / 刷新 velix.d.ts（VS Code 智能补全）"), this, &CustomTileStudioDialog::generateTypeDefinitions);
    dirMenu->addAction(tr("打开当前控件目录"), this, &CustomTileStudioDialog::openCurrentFolder);
    dirMenu->addAction(tr("转为软件托管（脱离外部目录）"), this, &CustomTileStudioDialog::adoptCurrentExtension);
    dirBtn->setMenu(dirMenu);

    auto *importBtn = new QPushButton(tr("导入"), this);
    importBtn->setToolTip(tr("从 .velixtile 安装包导入（软件独立托管，不受原文件影响）"));
    connect(importBtn, &QPushButton::clicked, this, &CustomTileStudioDialog::importExtensionFile);

    auto *exportBtn = new QPushButton(tr("导出"), this);
    exportBtn->setToolTip(tr("打包导出为 .velixtile 分享文件"));
    connect(exportBtn, &QPushButton::clicked, this, &CustomTileStudioDialog::exportCurrentExtension);

    m_removeBtn = new QPushButton(tr("删除"), this);
    connect(m_removeBtn, &QPushButton::clicked, this, &CustomTileStudioDialog::removeCurrentExtension);

    auto *leftGrid = new QGridLayout;
    leftGrid->setSpacing(6);
    leftGrid->addWidget(newBtn, 0, 0);
    leftGrid->addWidget(dirBtn, 0, 1);
    leftGrid->addWidget(importBtn, 1, 0);
    leftGrid->addWidget(exportBtn, 1, 1);
    leftGrid->addWidget(m_removeBtn, 2, 0, 1, 2);

    auto *leftPanel = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);
    auto *listTitle = new QLabel(tr("我的工作台控件"), leftPanel);
    listTitle->setProperty("role", "sectionTitle");
    leftLayout->addWidget(listTitle);
    leftLayout->addWidget(m_list, 1);
    leftLayout->addLayout(leftGrid);

    // ---- 中部编辑区：元信息 + 权限 + HTML/CSS/JS 代码 ----
    auto *editorPane = new QWidget(this);
    auto *editorLayout = new QVBoxLayout(editorPane);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(6);

    m_modeBanner = new QLabel(editorPane);
    m_modeBanner->setProperty("role", "note");
    m_modeBanner->setWordWrap(true);
    editorLayout->addWidget(m_modeBanner);

    m_idEdit = new QLineEdit(editorPane);
    m_idEdit->setPlaceholderText(tr("例如: motor-gauge（仅小写字母/数字/-/_）"));
    m_nameEdit = new QLineEdit(editorPane);
    m_nameEdit->setPlaceholderText(tr("在控件库与工作台显示的名字"));
    m_categoryEdit = new QLineEdit(editorPane);
    m_categoryEdit->setPlaceholderText(tr("自定义控件"));
    m_versionEdit = new QLineEdit(editorPane);
    m_versionEdit->setPlaceholderText(QStringLiteral("1.0.0"));
    m_authorEdit = new QLineEdit(editorPane);
    m_descEdit = new QLineEdit(editorPane);

    m_widthSpin = new QSpinBox(editorPane);
    m_widthSpin->setRange(12, 240);
    m_widthSpin->setValue(60);
    m_heightSpin = new QSpinBox(editorPane);
    m_heightSpin->setRange(10, 200);
    m_heightSpin->setValue(36);

    auto *metaGrid = new QGridLayout;
    metaGrid->setSpacing(6);
    metaGrid->addWidget(new QLabel(tr("ID:"), editorPane), 0, 0);
    metaGrid->addWidget(m_idEdit, 0, 1);
    metaGrid->addWidget(new QLabel(tr("名称:"), editorPane), 0, 2);
    metaGrid->addWidget(m_nameEdit, 0, 3);
    metaGrid->addWidget(new QLabel(tr("分类:"), editorPane), 1, 0);
    metaGrid->addWidget(m_categoryEdit, 1, 1);
    metaGrid->addWidget(new QLabel(tr("版本:"), editorPane), 1, 2);
    metaGrid->addWidget(m_versionEdit, 1, 3);

    auto *sizeRow = new QHBoxLayout;
    sizeRow->setSpacing(4);
    sizeRow->addWidget(m_widthSpin);
    sizeRow->addWidget(new QLabel(QStringLiteral("×"), editorPane));
    sizeRow->addWidget(m_heightSpin);
    sizeRow->addStretch();

    metaGrid->addWidget(new QLabel(tr("作者:"), editorPane), 2, 0);
    metaGrid->addWidget(m_authorEdit, 2, 1);
    metaGrid->addWidget(new QLabel(tr("网格:"), editorPane), 2, 2);
    metaGrid->addLayout(sizeRow, 2, 3);
    metaGrid->addWidget(new QLabel(tr("简介:"), editorPane), 3, 0);
    metaGrid->addWidget(m_descEdit, 3, 1, 1, 3);
    editorLayout->addLayout(metaGrid);

    auto *permWrap = new QGridLayout;
    permWrap->setSpacing(4);
    const QStringList perms = TileExtension::allPermissions();
    for (int i = 0; i < perms.size(); ++i) {
        const QString &perm = perms.at(i);
        auto *cb = new QCheckBox(TileExtension::permissionLabel(perm), editorPane);
        m_permChecks.insert(perm, cb);
        if (perm == QLatin1String("frames:read"))
            connect(cb, &QCheckBox::toggled, this, &CustomTileStudioDialog::syncPreviewFrameLogAcquire);
        permWrap->addWidget(cb, i / 3, i % 3);
    }
    editorLayout->addLayout(permWrap);

    auto *codeHeader = new QHBoxLayout;
    auto *codeTitle = new QLabel(tr("HTML / CSS / JavaScript（entry: index.html）"), editorPane);
    codeTitle->setProperty("role", "sectionTitle");
    auto *apiBtn = new QPushButton(tr("API 速查"), editorPane);
    apiBtn->setProperty("size", "small");
    connect(apiBtn, &QPushButton::clicked, this, &CustomTileStudioDialog::showApiReference);
    codeHeader->addWidget(codeTitle);
    codeHeader->addStretch();
    codeHeader->addWidget(apiBtn);
    editorLayout->addLayout(codeHeader);

    m_codeEdit = new QPlainTextEdit(editorPane);
    m_codeEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_codeEdit->setTabStopDistance(QFontMetricsF(m_codeEdit->font()).horizontalAdvance(QLatin1Char(' ')) * 2);
    m_codeEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
    editorLayout->addWidget(m_codeEdit, 1);

    // ---- 右侧实时预览区 ----
    auto *previewPane = new QWidget(this);
    auto *previewLayout = new QVBoxLayout(previewPane);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(6);

    auto *previewHeader = new QHBoxLayout;
    auto *previewTitle = new QLabel(tr("实时预览（已连接真实通道 & 主题）"), previewPane);
    previewTitle->setProperty("role", "sectionTitle");
    auto *reloadPreviewBtn = new QPushButton(tr("刷新预览"), previewPane);
    reloadPreviewBtn->setProperty("size", "small");
    connect(reloadPreviewBtn, &QPushButton::clicked, this, &CustomTileStudioDialog::refreshPreview);
    previewHeader->addWidget(previewTitle);
    previewHeader->addStretch();
    previewHeader->addWidget(reloadPreviewBtn);
    previewLayout->addLayout(previewHeader);

    auto *previewFrame = new QFrame(previewPane);
    previewFrame->setProperty("role", "tile");
    auto *frameLayout = new QVBoxLayout(previewFrame);
    frameLayout->setContentsMargins(6, 24, 6, 14);
    m_preview = new WebViewHost(previewFrame);
    frameLayout->addWidget(m_preview);

    auto *consoleWrap = new QWidget(previewPane);
    auto *consoleLayout = new QVBoxLayout(consoleWrap);
    consoleLayout->setContentsMargins(0, 2, 0, 0);
    consoleLayout->setSpacing(3);
    auto *consoleHeader = new QHBoxLayout;
    auto *consoleTitle = new QLabel(tr("控制台输出（onerror / console）"), consoleWrap);
    consoleTitle->setProperty("role", "note");
    auto *clearLogBtn = new QPushButton(tr("清空"), consoleWrap);
    clearLogBtn->setProperty("size", "small");
    connect(clearLogBtn, &QPushButton::clicked, this, [this] {
        if (m_consoleLog)
            m_consoleLog->clear();
    });
    consoleHeader->addWidget(consoleTitle);
    consoleHeader->addStretch();
    consoleHeader->addWidget(clearLogBtn);
    m_consoleLog = new QPlainTextEdit(consoleWrap);
    m_consoleLog->setReadOnly(true);
    m_consoleLog->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_consoleLog->setMaximumHeight(130);
    consoleLayout->addLayout(consoleHeader);
    consoleLayout->addWidget(m_consoleLog, 1);

    auto *previewSplit = new QSplitter(Qt::Vertical, previewPane);
    previewSplit->addWidget(previewFrame);
    previewSplit->addWidget(consoleWrap);
    previewSplit->setStretchFactor(0, 4);
    previewSplit->setStretchFactor(1, 1);
    previewLayout->addWidget(previewSplit, 1);

    auto *rightSplit = new QSplitter(Qt::Horizontal, this);
    rightSplit->addWidget(editorPane);
    rightSplit->addWidget(previewPane);
    rightSplit->setStretchFactor(0, 3);
    rightSplit->setStretchFactor(1, 2);

    auto *mainSplit = new QSplitter(Qt::Horizontal, this);
    mainSplit->addWidget(leftPanel);
    mainSplit->addWidget(rightSplit);
    mainSplit->setStretchFactor(0, 0);
    mainSplit->setStretchFactor(1, 1);

    // ---- 底部按钮栏 ----
    m_statusLabel = new QLabel(this);
    m_statusLabel->setProperty("role", "note");

    m_saveBtn = new QPushButton(tr("保存并热更新"), this);
    m_saveBtn->setProperty("role", "primary");
    connect(m_saveBtn, &QPushButton::clicked, this, [this] { saveCurrent(true); });

    m_addBtn = new QPushButton(tr("添加到当前工作台"), this);
    connect(m_addBtn, &QPushButton::clicked, this, [this] {
        if (!saveCurrent(false))
            return;
        emit addToWorkspaceRequested(CustomTile::typePrefix() + m_currentId);
    });

    auto *closeBtn = new QPushButton(tr("关闭"), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    auto *bottomRow = new QHBoxLayout;
    bottomRow->addWidget(m_statusLabel, 1);
    bottomRow->addWidget(m_addBtn);
    bottomRow->addWidget(m_saveBtn);
    bottomRow->addWidget(closeBtn);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 10, 10, 10);
    rootLayout->setSpacing(8);
    rootLayout->addWidget(mainSplit, 1);
    rootLayout->addLayout(bottomRow);

    auto *saveShortcut = new QShortcut(QKeySequence::Save, this);
    connect(saveShortcut, &QShortcut::activated, this, [this] { saveCurrent(true); });

    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *cur, QListWidgetItem *) {
        if (m_suppressListSync || !cur || !m_store)
            return;
        const QString id = cur->data(Qt::UserRole).toString();
        if (auto ext = m_store->find(id))
            loadExtensionIntoEditor(*ext, false);
    });

    connect(m_preview, &WebViewHost::bridgeMessageReceived, this, &CustomTileStudioDialog::onPreviewBridgeMessage);
    connect(m_preview, &WebViewHost::pageLoaded, this, [this] {
        m_previewLoaded = true;
        pushPreviewTheme();
        pushPreviewChannels(true);
        pushPreviewTimeWindow(true);
        if (m_host.connectionState)
            onConnectionStateChanged(m_host.connectionState());
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &CustomTileStudioDialog::pushPreviewTheme);

    if (m_channels) {
        auto onTopo = [this] { pushPreviewTopology(); };
        connect(m_channels, &ChannelStore::channelsChanged, this, onTopo);
        connect(m_channels, &ChannelStore::virtualChannelInserted, this, onTopo);
        connect(m_channels, &ChannelStore::virtualChannelRemoved, this, onTopo);
        connect(m_channels, &ChannelStore::dataCleared, this, onTopo);
    }
    if (m_host.timeWindow) {
        connect(m_host.timeWindow, &TimeWindow::changed, this, [this] {
            m_previewTimeWindowDirty = true;
        });
    }

    if (m_store) {
        connect(m_store, &TileExtensionStore::extensionUpserted, this, [this](const QString &id) {
            if (!m_suppressListSync && id == m_currentId) {
                if (auto ext = m_store->find(id)) {
                    loadExtensionIntoEditor(*ext, false);
                    m_statusLabel->setText(tr("检测到文件变更，已自动热更新：%1").arg(id));
                }
            }
            refreshList(m_currentId);
        });
    }

    m_previewTimer = new QTimer(this);
    m_previewTimer->setInterval(33);
    connect(m_previewTimer, &QTimer::timeout, this, &CustomTileStudioDialog::pushPreviewTick);
    m_previewTimer->start();

    refreshList(initialId);
    if (m_list->count() == 0) {
        createTemplateExtension(QStringLiteral("gauge"), false);
    }
}

CustomTileStudioDialog::~CustomTileStudioDialog()
{
    if (m_previewFrameLogAcquired && m_host.frameLog) {
        m_host.frameLog->release();
        m_previewFrameLogAcquired = false;
    }
}

void CustomTileStudioDialog::refreshList(const QString &selectId)
{
    m_suppressListSync = true;
    const QString targetId = selectId.isEmpty() ? m_currentId : selectId;
    m_list->clear();
    int selectRow = -1;
    if (m_store) {
        const auto &exts = m_store->extensions();
        for (int i = 0; i < exts.size(); ++i) {
            const TileExtension &ext = exts.at(i);
            const QString tag = ext.isDevLinked() ? tr("[开发热监听]") : tr("[软件托管]");
            auto *item = new QListWidgetItem(QStringLiteral("%1 %2\n%3").arg(tag, ext.name, ext.id), m_list);
            item->setData(Qt::UserRole, ext.id);
            if (ext.id == targetId)
                selectRow = i;
        }
    }
    if (selectRow >= 0) {
        m_list->setCurrentRow(selectRow);
    } else if (m_list->count() > 0 && m_currentId.isEmpty()) {
        m_list->setCurrentRow(0);
    }
    m_suppressListSync = false;

    if (!m_isNewDraft && m_list->currentItem() && m_store) {
        const QString id = m_list->currentItem()->data(Qt::UserRole).toString();
        if (id != m_currentId) {
            if (auto ext = m_store->find(id))
                loadExtensionIntoEditor(*ext, false);
        }
    }
}

void CustomTileStudioDialog::loadExtensionIntoEditor(const TileExtension &ext, bool isNew)
{
    m_isNewDraft = isNew;
    m_currentId = isNew ? QString() : ext.id;
    m_currentDevLinked = ext.isDevLinked();
    m_currentSourceDir = ext.sourceDir;
    m_previewSettings = ext.defaultSettings;

    m_idEdit->setText(ext.id);
    m_idEdit->setReadOnly(!isNew);
    m_nameEdit->setText(ext.name);
    m_categoryEdit->setText(ext.category);
    m_versionEdit->setText(ext.version);
    m_authorEdit->setText(ext.author);
    m_descEdit->setText(ext.description);
    m_widthSpin->setValue(ext.defaultSize.width());
    m_heightSpin->setValue(ext.defaultSize.height());

    for (auto it = m_permChecks.constBegin(); it != m_permChecks.constEnd(); ++it)
        it.value()->setChecked(ext.permissions.contains(it.key()));

    m_codeEdit->setPlainText(ext.html);

    if (ext.isDevLinked()) {
        m_modeBanner->setText(tr("模式：外部开发目录热监听（修改外部文件保存即生效） · 路径：%1")
                                   .arg(QDir::toNativeSeparators(ext.sourceDir)));
        m_removeBtn->setText(tr("取消热监听绑定"));
    } else if (isNew) {
        m_modeBanner->setText(tr("模式：新建草稿（点击「保存并热更新」写入软件托管目录）"));
        m_removeBtn->setText(tr("删除"));
    } else {
        m_modeBanner->setText(tr("模式：软件独立托管（已脱离原外部文件影响） · 路径：%1")
                                   .arg(QDir::toNativeSeparators(ext.dirPath)));
        m_removeBtn->setText(tr("删除"));
    }

    refreshPreview();
}

TileExtension CustomTileStudioDialog::gatherFromEditor() const
{
    TileExtension ext;
    ext.id = m_idEdit->text().trimmed();
    ext.name = m_nameEdit->text().trimmed();
    ext.category = m_categoryEdit->text().trimmed();
    ext.version = m_versionEdit->text().trimmed();
    ext.author = m_authorEdit->text().trimmed();
    ext.description = m_descEdit->text().trimmed();
    ext.defaultSize = QSize(m_widthSpin->value(), m_heightSpin->value());
    ext.minSize = QSize(qMin(24, ext.defaultSize.width()), qMin(16, ext.defaultSize.height()));
    ext.entry = QStringLiteral("index.html");
    ext.html = m_codeEdit->toPlainText();
    if (m_currentDevLinked && !m_currentSourceDir.isEmpty())
        ext.sourceDir = m_currentSourceDir;

    QStringList perms;
    for (const QString &perm : TileExtension::allPermissions()) {
        if (m_permChecks.contains(perm) && m_permChecks.value(perm)->isChecked())
            perms.append(perm);
    }
    ext.permissions = perms;
    ext.defaultSettings = m_previewSettings;
    return ext;
}

bool CustomTileStudioDialog::saveCurrent(bool showFeedback)
{
    if (!m_store)
        return false;
    const TileExtension ext = gatherFromEditor();
    QString error;
    m_suppressListSync = true;
    const bool ok = m_store->installOrUpdate(ext, {}, &error);
    m_suppressListSync = false;
    if (!ok) {
        QMessageBox::warning(this, tr("保存失败"), error);
        return false;
    }

    m_isNewDraft = false;
    m_currentId = ext.id;
    m_idEdit->setReadOnly(true);
    refreshList(ext.id);
    if (auto saved = m_store->find(ext.id))
        loadExtensionIntoEditor(*saved, false);
    if (showFeedback)
        m_statusLabel->setText(tr("已保存并热更新工作台控件「%1」").arg(ext.name));
    return true;
}

void CustomTileStudioDialog::syncPreviewFrameLogAcquire()
{
    const auto permIt = m_permChecks.constFind(QStringLiteral("frames:read"));
    const bool want = (permIt != m_permChecks.constEnd() && permIt.value()->isChecked()) && m_host.frameLog;
    if (want && !m_previewFrameLogAcquired) {
        m_host.frameLog->acquire();
        m_previewFrameLogAcquired = true;
        m_previewLastFrameSeq = m_host.frameLog->lastSequence();
    } else if (!want && m_previewFrameLogAcquired) {
        if (m_host.frameLog)
            m_host.frameLog->release();
        m_previewFrameLogAcquired = false;
    }
}

void CustomTileStudioDialog::appendConsoleLog(const QString &level, const QString &message)
{
    if (!m_consoleLog || message.isEmpty())
        return;
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    m_consoleLog->appendPlainText(QStringLiteral("[%1] [%2] %3").arg(ts, level.toUpper(), message));
}

void CustomTileStudioDialog::refreshPreview()
{
    if (!m_preview)
        return;
    m_previewLoaded = false;
    m_previewPendingTerminalLines = QJsonArray();

    const TileExtension ext = gatherFromEditor();
    m_preview->setNetworkAllowed(ext.permissions.contains(QStringLiteral("network")));

    QString activeDir = m_currentSourceDir;
    if (activeDir.isEmpty() && m_store && !m_currentId.isEmpty()) {
        if (auto saved = m_store->find(m_currentId))
            activeDir = saved->dirPath;
    }

    const QJsonObject colors = CustomTile::snapshotThemeColors();
    const bool allowCh = ext.permissions.contains(QStringLiteral("channels:read"));
    const QJsonArray channels = allowCh ? CustomTile::snapshotChannels(m_channels) : QJsonArray();
    const QJsonObject stats = allowCh
                                  ? CustomTile::snapshotChannelStats(m_channels)
                                  : CustomTile::snapshotChannelStats(nullptr);
    const QJsonObject conn = m_host.connectionState ? m_host.connectionState() : QJsonObject();
    const QJsonObject tw = CustomTile::snapshotTimeWindow(m_host.timeWindow);
    const QString bootstrap = CustomTile::buildBootstrapScript(
        ext, colors, Theme::isDark(), m_previewSettings, channels, conn, tw, stats);

    syncPreviewFrameLogAcquire();
    if (!activeDir.isEmpty()) {
        m_preview->setLocalAssetRoot(activeDir, ext.id.isEmpty() ? QStringLiteral("preview") : ext.id);
        m_preview->setEntryHtmlOverride(ext.entry, ext.html);
        m_preview->loadLocalEntry(ext.entry, bootstrap);
    } else {
        m_preview->setLocalAssetRoot(QString(), QString());
        m_preview->setEntryHtmlOverride(QString(), QString());
        m_preview->setHtml(ext.html, QUrl(), bootstrap);
    }
}

void CustomTileStudioDialog::pushPreviewTick()
{
    if (!m_previewLoaded)
        return;
    pushPreviewChannels(false);
    pushPreviewTimeWindow(false);
    pushPreviewFrames();
    flushPreviewTerminal();
}

void CustomTileStudioDialog::pushPreviewChannels(bool force)
{
    if (!m_previewLoaded || !m_channels)
        return;
    const auto permIt = m_permChecks.constFind(QStringLiteral("channels:read"));
    if (permIt == m_permChecks.constEnd() || !permIt.value()->isChecked())
        return;

    const int n = m_channels->count();
    bool changed = force || (n != m_lastPreviewChannels);
    if (!changed) {
        for (int i = 0; i < n; ++i) {
            const double v = double(m_channels->latestValue(i));
            const double prev = m_lastPreviewValues.at(i);
            if ((std::isnan(v) != std::isnan(prev)) || (std::isfinite(v) && v != prev)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed)
        return;

    m_lastPreviewChannels = n;
    m_lastPreviewValues.resize(n);
    for (int i = 0; i < n; ++i)
        m_lastPreviewValues[i] = double(m_channels->latestValue(i));
    const QJsonObject payload{
        {QStringLiteral("channels"), CustomTile::snapshotChannels(m_channels)},
        {QStringLiteral("stats"), CustomTile::snapshotChannelStats(m_channels)},
    };
    m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("channels"), payload));
}

void CustomTileStudioDialog::pushPreviewTopology()
{
    if (!m_previewLoaded || !m_channels)
        return;
    const auto permIt = m_permChecks.constFind(QStringLiteral("channels:read"));
    if (permIt == m_permChecks.constEnd() || !permIt.value()->isChecked())
        return;
    const QJsonObject payload{
        {QStringLiteral("channels"), CustomTile::snapshotChannels(m_channels)},
        {QStringLiteral("stats"), CustomTile::snapshotChannelStats(m_channels)},
    };
    m_lastPreviewChannels = m_channels->count();
    m_lastPreviewValues.resize(m_lastPreviewChannels);
    for (int i = 0; i < m_lastPreviewChannels; ++i)
        m_lastPreviewValues[i] = double(m_channels->latestValue(i));
    m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("channels.topology"), payload));
}

void CustomTileStudioDialog::pushPreviewTimeWindow(bool force)
{
    if (!m_previewLoaded || !m_host.timeWindow)
        return;
    if (!force && !m_previewTimeWindowDirty)
        return;
    m_previewTimeWindowDirty = false;
    m_preview->evaluateJavaScript(
        CustomTile::buildDispatchScript(QStringLiteral("timeWindow"), CustomTile::snapshotTimeWindow(m_host.timeWindow)));
}

void CustomTileStudioDialog::pushPreviewFrames()
{
    if (!m_previewLoaded || !m_host.frameLog)
        return;
    const auto permIt = m_permChecks.constFind(QStringLiteral("frames:read"));
    if (permIt == m_permChecks.constEnd() || !permIt.value()->isChecked())
        return;
    qint64 nextSeq = m_previewLastFrameSeq;
    const QJsonArray arr = CustomTile::snapshotFrames(m_host.frameLog, m_previewLastFrameSeq, 60, &nextSeq);
    m_previewLastFrameSeq = nextSeq;
    if (!arr.isEmpty())
        m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("frames"), arr));
}

void CustomTileStudioDialog::flushPreviewTerminal()
{
    if (!m_previewLoaded || m_previewPendingTerminalLines.isEmpty())
        return;
    const auto permIt = m_permChecks.constFind(QStringLiteral("terminal:read"));
    if (permIt == m_permChecks.constEnd() || !permIt.value()->isChecked())
        return;
    const QJsonArray batch = m_previewPendingTerminalLines;
    m_previewPendingTerminalLines = QJsonArray();
    m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("terminal"), batch));
}

void CustomTileStudioDialog::onConnectionStateChanged(const QJsonObject &state)
{
    if (!m_previewLoaded || !m_preview)
        return;
    m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("connection"), state));
}

void CustomTileStudioDialog::onTerminalLineAdded(const QJsonObject &entry)
{
    const auto permIt = m_permChecks.constFind(QStringLiteral("terminal:read"));
    if (permIt == m_permChecks.constEnd() || !permIt.value()->isChecked())
        return;
    m_previewPendingTerminalLines.append(entry);
    while (m_previewPendingTerminalLines.size() > 100)
        m_previewPendingTerminalLines.removeFirst();
}

void CustomTileStudioDialog::pushPreviewTheme()
{
    if (!m_previewLoaded)
        return;
    const QJsonObject colors = CustomTile::snapshotThemeColors();
    const bool dark = Theme::isDark();
    m_preview->evaluateJavaScript(CustomTile::buildCssVarsScript(colors, dark));
    const auto permIt = m_permChecks.constFind(QStringLiteral("theme:read"));
    const bool allowTheme = (permIt != m_permChecks.constEnd() && permIt.value()->isChecked());
    const QJsonObject payload{
        {QStringLiteral("dark"), dark},
        {QStringLiteral("colors"), allowTheme ? colors : QJsonObject()},
    };
    m_preview->evaluateJavaScript(CustomTile::buildDispatchScript(QStringLiteral("theme"), payload));
}

void CustomTileStudioDialog::onPreviewBridgeMessage(const QJsonObject &message)
{
    const QString type = message.value(QStringLiteral("type")).toString();
    const QString reqId = message.value(QStringLiteral("reqId")).toString();
    auto permOn = [this](const QString &perm) {
        return m_permChecks.contains(perm) && m_permChecks.value(perm)->isChecked();
    };

    if (type == QLatin1String("channels.history")) {
        if (!permOn(QStringLiteral("channels:read"))) {
            if (!reqId.isEmpty())
                m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("missing channels:read")));
            return;
        }
        int idx = -1;
        QString chName, chUnit;
        const QJsonArray vals = CustomTile::snapshotChannelHistory(
            m_channels,
            message.value(QStringLiteral("channel")),
            message.value(QStringLiteral("maxPoints")).toInt(200),
            &idx, &chName, &chUnit);
        if (!reqId.isEmpty()) {
            m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, QJsonObject{
                {QStringLiteral("index"), idx},
                {QStringLiteral("name"), chName},
                {QStringLiteral("unit"), chUnit},
                {QStringLiteral("values"), vals},
            }));
        }
    } else if (type == QLatin1String("channels.range")) {
        if (!permOn(QStringLiteral("channels:read"))) {
            if (!reqId.isEmpty())
                m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("missing channels:read")));
            return;
        }
        const QJsonObject res = TileExtension::queryChannelRange(
            m_channels,
            message.value(QStringLiteral("channel")),
            message.value(QStringLiteral("fromFrame")).toInteger(-1),
            message.value(QStringLiteral("count")).toInteger(5000),
            message.value(QStringLiteral("targetPoints")).toInt(1000));
        if (!reqId.isEmpty())
            m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, res));
    } else if (type == QLatin1String("terminal.recent")) {
        if (!permOn(QStringLiteral("terminal:read"))) {
            if (!reqId.isEmpty())
                m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("missing terminal:read")));
            return;
        }
        const int limit = qBound(1, message.value(QStringLiteral("limit")).toInt(50), 300);
        const QJsonArray arr = m_host.recentTerminalLines ? m_host.recentTerminalLines(limit) : QJsonArray();
        if (!reqId.isEmpty())
            m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, arr));
    } else if (type == QLatin1String("frames.recent")) {
        if (!permOn(QStringLiteral("frames:read"))) {
            if (!reqId.isEmpty())
                m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("missing frames:read")));
            return;
        }
        const int limit = qBound(1, message.value(QStringLiteral("limit")).toInt(50), 500);
        const QJsonArray arr = CustomTile::snapshotFrames(m_host.frameLog, 0, limit);
        if (!reqId.isEmpty())
            m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, arr));
    } else if (type.startsWith(QLatin1String("timeWindow."))) {
        if (permOn(QStringLiteral("timewindow:control")))
            CustomTile::applyTimeWindowCommand(type, message, m_host.timeWindow);
    } else if (type == QLatin1String("debug.log")) {
        appendConsoleLog(message.value(QStringLiteral("level")).toString(QStringLiteral("log")),
                         message.value(QStringLiteral("message")).toString());
    } else if (type == QLatin1String("device.send")) {
        if (!permOn(QStringLiteral("device:send")))
            return;
        m_statusLabel->setText(tr("预览捕获发送指令：%1").arg(message.value(QStringLiteral("data")).toString().trimmed()));
    } else if (type == QLatin1String("automation.getVar")) {
        if (!permOn(QStringLiteral("automation")) || !m_automation) {
            if (!reqId.isEmpty())
                m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, {}, QStringLiteral("automation unavailable")));
            return;
        }
        const QString varName = message.value(QStringLiteral("name")).toString();
        if (!reqId.isEmpty())
            m_preview->evaluateJavaScript(CustomTile::buildResolveScript(reqId, m_automation->variables().value(varName)));
    } else if (type == QLatin1String("automation.setVar")) {
        m_statusLabel->setText(tr("预览捕获设置变量：%1 = %2")
                                   .arg(message.value(QStringLiteral("name")).toString(),
                                        message.value(QStringLiteral("value")).toString()));
    } else if (type == QLatin1String("automation.runFlow")) {
        m_statusLabel->setText(tr("预览捕获触发流程：%1").arg(message.value(QStringLiteral("flowId")).toString()));
    } else if (type == QLatin1String("storage.set")) {
        if (permOn(QStringLiteral("storage")))
            m_previewSettings.insert(message.value(QStringLiteral("key")).toString(), message.value(QStringLiteral("value")));
    } else if (type == QLatin1String("storage.setAll")) {
        if (permOn(QStringLiteral("storage")))
            m_previewSettings = message.value(QStringLiteral("settings")).toObject();
    }
}

QString CustomTileStudioDialog::suggestUniqueId(const QString &base) const
{
    if (!m_store || !m_store->contains(base))
        return base;
    for (int i = 2; i < 999; ++i) {
        const QString candidate = QStringLiteral("%1-%2").arg(base).arg(i);
        if (!m_store->contains(candidate))
            return candidate;
    }
    return base + QStringLiteral("-custom");
}

void CustomTileStudioDialog::createTemplateExtension(const QString &kind, bool externalProject)
{
    const QString id = suggestUniqueId(
        kind == QLatin1String("dashboard") ? QStringLiteral("my-dashboard")
                                           : (kind == QLatin1String("blank") ? QStringLiteral("my-tile") : QStringLiteral("my-gauge")));
    const QString name = (kind == QLatin1String("dashboard"))
                             ? tr("我的多通道面板")
                             : (kind == QLatin1String("blank") ? tr("我的空白控件") : tr("我的环形仪表"));
    TileExtension tpl = TileExtensionStore::createStarterTemplate(id, name, kind);

    if (externalProject && m_store) {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("选择新建外部开发项目的文件夹"));
        if (dir.isEmpty())
            return;
        bool ok = false;
        const QString folderName = QInputDialog::getText(
            this, tr("项目文件夹名"), tr("将在所选目录下创建开发项目（含 manifest.json 与 index.html）："),
            QLineEdit::Normal, id, &ok).trimmed();
        if (!ok || !TileExtension::isValidId(folderName)) {
            if (ok)
                QMessageBox::warning(this, tr("ID 无效"), tr("文件夹/控件 ID 需为 2~48 位小写字母、数字、- 或 _。"));
            return;
        }
        tpl.id = suggestUniqueId(folderName);
        const QString targetDir = QDir(dir).filePath(folderName);
        QString error;
        if (!m_store->createExternalDevProject(targetDir, tpl, &error)) {
            QMessageBox::warning(this, tr("创建失败"), error);
            return;
        }
        refreshList(tpl.id);
        if (auto loaded = m_store->find(tpl.id))
            loadExtensionIntoEditor(*loaded, false);
        m_statusLabel->setText(tr("已创建外部热监听项目，可用 VS Code 打开编辑：%1").arg(targetDir));
        return;
    }

    loadExtensionIntoEditor(tpl, true);
    m_statusLabel->setText(tr("已创建模板草稿，请编辑后点击「保存并热更新」"));
}

void CustomTileStudioDialog::linkExternalFolder()
{
    if (!m_store)
        return;
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择包含 manifest.json 的外部开发目录（热监听）"));
    if (dir.isEmpty())
        return;
    QString id, error;
    if (!m_store->linkDevFolder(dir, &id, &error)) {
        QMessageBox::warning(this, tr("绑定失败"), error);
        return;
    }
    refreshList(id);
    if (auto loaded = m_store->find(id))
        loadExtensionIntoEditor(*loaded, false);
    m_statusLabel->setText(tr("已绑定外部目录热监听：%1").arg(id));
}

void CustomTileStudioDialog::importExternalFolderManaged()
{
    if (!m_store)
        return;
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择外部控件目录（复制导入并由软件托管）"));
    if (dir.isEmpty())
        return;
    QString id, error;
    if (!m_store->importFromFolder(dir, &id, &error)) {
        QMessageBox::warning(this, tr("导入失败"), error);
        return;
    }
    refreshList(id);
    if (auto loaded = m_store->find(id))
        loadExtensionIntoEditor(*loaded, false);
    m_statusLabel->setText(tr("已从外部目录导入为软件托管控件：%1（不再受原目录改动影响）").arg(id));
}

void CustomTileStudioDialog::adoptCurrentExtension()
{
    if (!m_store || m_currentId.isEmpty())
        return;
    QString error;
    if (!m_store->adoptDevFolder(m_currentId, &error)) {
        QMessageBox::warning(this, tr("转换失败"), error);
        return;
    }
    refreshList(m_currentId);
    if (auto loaded = m_store->find(m_currentId))
        loadExtensionIntoEditor(*loaded, false);
    m_statusLabel->setText(tr("已转为软件独立托管：%1").arg(m_currentId));
}

void CustomTileStudioDialog::generateTypeDefinitions()
{
    QString targetDir = m_currentSourceDir;
    if (targetDir.isEmpty() && m_store && !m_currentId.isEmpty()) {
        if (auto ext = m_store->find(m_currentId))
            targetDir = ext->isDevLinked() ? ext->sourceDir : ext->dirPath;
    }
    if (targetDir.isEmpty()) {
        targetDir = QFileDialog::getExistingDirectory(this, tr("选择要写入 velix.d.ts 的开发目录"));
        if (targetDir.isEmpty())
            return;
    }

    QString error;
    if (!TileExtensionStore::ensureTypeDefinitionsInDir(targetDir, &error)) {
        QMessageBox::warning(this, tr("生成失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已生成/更新 velix.d.ts 到：%1").arg(QDir::toNativeSeparators(targetDir)));
}

void CustomTileStudioDialog::openCurrentFolder()
{
    if (!m_store || m_currentId.isEmpty())
        return;
    if (auto ext = m_store->find(m_currentId)) {
        const QString dir = ext->isDevLinked() ? ext->sourceDir : ext->dirPath;
        if (!dir.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    }
}

void CustomTileStudioDialog::importExtensionFile()
{
    const QString id = importWithConfirmation(m_store, this);
    if (id.isEmpty())
        return;
    refreshList(id);
    if (auto loaded = m_store->find(id))
        loadExtensionIntoEditor(*loaded, false);
    m_statusLabel->setText(tr("已导入控件（软件独立托管）：%1").arg(id));
}

void CustomTileStudioDialog::exportCurrentExtension()
{
    if (!m_store)
        return;
    if (!saveCurrent(false))
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出自定义控件"), m_currentId + QStringLiteral(".velixtile"), tr("Velix 自定义控件 (*.velixtile)"));
    if (path.isEmpty())
        return;
    QString error;
    if (!m_store->exportPackage(m_currentId, path, &error)) {
        QMessageBox::warning(this, tr("导出失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已导出 .velixtile 到：%1").arg(QDir::toNativeSeparators(path)));
}

void CustomTileStudioDialog::removeCurrentExtension()
{
    if (!m_store || m_currentId.isEmpty())
        return;
    const bool devLinked = m_currentDevLinked;
    const QString msg = devLinked
                            ? tr("确定取消对外部开发目录「%1」的热监听绑定吗？（不会删除你磁盘上的外部源代码）").arg(m_currentId)
                            : tr("确定删除软件托管控件「%1」吗？此操作不可撤销。").arg(m_currentId);
    if (QMessageBox::question(this, tr("确认操作"), msg) != QMessageBox::Yes)
        return;

    QString error;
    if (!m_store->remove(m_currentId, &error)) {
        QMessageBox::warning(this, tr("操作失败"), error);
        return;
    }
    m_currentId.clear();
    m_currentDevLinked = false;
    m_currentSourceDir.clear();
    refreshList();
    if (m_list->count() == 0)
        createTemplateExtension(QStringLiteral("gauge"), false);
}

void CustomTileStudioDialog::showApiReference()
{
    const QString doc = tr(
        "Velix 自定义工作台控件 JS SDK v2（window.velix）\n\n"
        "多文件与 VS Code 智能补全：\n"
        "  • 控件通过 velix-tile://<id>/ 加载，原生支持 ES Module (import ... from './mod.js') 与相对资源。\n"
        "  • 外部开发目录会自动生成 velix.d.ts，脚本顶部加 /// <reference path=\"./velix.d.ts\" /> 即可获得全量补全。\n\n"
        "1. 通道数据与区间降采样（channels:read）：\n"
        "  velix.channels.list()                      // [{ index, name, unit, color, value, virtual, static }]\n"
        "  velix.channels.get(nameOrIndex)\n"
        "  velix.channels.stats()                     // { count, totalFrames, bufferedFrames, capacity }\n"
        "  velix.channels.onFrame((channels, stats) => ...)\n"
        "  velix.channels.onTopologyChange(ev => ...) // 通道增删/改名/清空事件\n"
        "  await velix.channels.history(ch, maxPoints)\n"
        "  await velix.channels.range(ch, { fromFrame, count, targetPoints }) // C++ min-max 降采样查询\n\n"
        "2. 终端、协议帧、连接与时间窗联动：\n"
        "  await velix.terminal.recent(limit) / velix.terminal.onLine(cb)        // 需 terminal:read\n"
        "  await velix.frames.recent(limit)   / velix.frames.onFrame(cb)         // 需 frames:read\n"
        "  velix.connection.state()           / velix.connection.onChange(cb)\n"
        "  velix.timeWindow.state()           / velix.timeWindow.onChange(cb)\n"
        "  velix.timeWindow.setPaused/setSize/setCursorsShown/setCursorFrame/scrollTo // 需 timewindow:control\n\n"
        "3. 设备发送、自动化与主题/持久化：\n"
        "  velix.device.send('AT\\r\\n', { hex: false })                          // 需 device:send\n"
        "  await velix.automation.getVar(k) / setVar(k, v) / runFlow(id)         // 需 automation\n"
        "  velix.theme.isDark() / colors() / onChange(cb) + CSS 变量 --velix-*\n"
        "    (--velix-bg / tile-bg / surface / surface-alt / border / text / muted / text-muted / accent / success / warning / danger，\n"
        "     底色随外观的不透明度变化，页面不要另写深色底)\n"
        "  velix.storage.get(k, def) / set(k, v) / getAll() / setAll(obj)        // 需 storage\n"
        "  velix.tile.setTitle('新标题') / velix.tile.fitAspectRatio(16, 9)   // 按内容比例调整控件大小\n"
        "  velix.tile.setAspectLock(16, 9)    // 拖动缩放时保持比例，传 0 取消");
    QMessageBox::information(this, tr("window.velix SDK v2 API 速查"), doc);
}

QString CustomTileStudioDialog::importWithConfirmation(TileExtensionStore *store, QWidget *parent)
{
    if (!store)
        return {};
    const QString path = QFileDialog::getOpenFileName(
        parent, tr("导入自定义工作台控件"), QString(), tr("Velix 自定义控件 (*.velixtile);;所有文件 (*)"));
    if (path.isEmpty())
        return {};

    TileExtension ext;
    QMap<QString, QByteArray> extraFiles;
    QString error;
    if (!TileExtensionStore::parsePackage(path, &ext, &extraFiles, &error)) {
        QMessageBox::warning(parent, tr("导入失败"), error);
        return {};
    }

    QStringList permLines;
    bool hasHighRisk = false;
    for (const QString &perm : ext.permissions) {
        const bool danger = TileExtension::isDangerousPermission(perm);
        if (danger)
            hasHighRisk = true;
        permLines.append(QStringLiteral("• %1").arg(TileExtension::permissionLabel(perm)));
    }
    if (permLines.isEmpty())
        permLines.append(tr("• 无特殊权限"));

    QString summary = tr("即将导入工作台控件「%1」（ID: %2，版本: %3）")
                          .arg(ext.name, ext.id, ext.version);
    if (!ext.author.isEmpty())
        summary += tr("\n作者：%1").arg(ext.author);
    if (store->contains(ext.id))
        summary += tr("\n注意：本地已存在同 ID 控件，导入后将覆盖并转为软件独立托管。");
    summary += tr("\n\n申请权限：\n%1\n\n导入后将复制进软件托管目录，不再受原安装包文件改动或删除影响。")
                   .arg(permLines.join(QLatin1Char('\n')));

    QMessageBox box(hasHighRisk ? QMessageBox::Warning : QMessageBox::Question,
                    tr("确认导入自定义控件"),
                    summary,
                    QMessageBox::NoButton,
                    parent);
    QPushButton *yesBtn = box.addButton(tr("确认导入"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != yesBtn)
        return {};

    ext.sourceDir.clear();
    if (!store->installOrUpdate(ext, extraFiles, &error)) {
        QMessageBox::warning(parent, tr("导入失败"), error);
        return {};
    }
    return ext.id;
}

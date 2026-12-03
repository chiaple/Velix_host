#include "ui/pluginmarketplacedialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QUrl>
#include <QVBoxLayout>

PluginMarketplaceDialog::PluginMarketplaceDialog(AppPluginStore *store, QWidget *parent)
    : QDialog(parent)
    , m_store(store)
{
    setWindowTitle(tr("Velix 插件市场与扩展沙盒"));
    resize(1060, 680);
    setMinimumSize(820, 520);

    // ---- 顶部搜索与操作栏 ----
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(tr("搜索插件名称、功能或作者…"));
    m_search->setClearButtonEnabled(true);

    m_categoryBox = new QComboBox(this);
    m_scopeBox = new QComboBox(this);
    m_scopeBox->addItem(tr("全部市场"), QStringLiteral("all"));
    m_scopeBox->addItem(tr("已安装"), QStringLiteral("installed"));

    auto *refreshBtn = new QPushButton(tr("刷新在线源"), this);
    auto *importBtn = new QPushButton(tr("导入 .vxext…"), this);
    auto *newWebBtn = new QPushButton(tr("新建网页插件…"), this);
    newWebBtn->setToolTip(tr("将任意网页（如音乐、文档、协同面板）封装为独立沙盒侧边栏插件"));

    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(6);
    topRow->addWidget(m_search, 1);
    topRow->addWidget(m_categoryBox);
    topRow->addWidget(m_scopeBox);
    topRow->addWidget(refreshBtn);
    topRow->addWidget(importBtn);
    topRow->addWidget(newWebBtn);

    // ---- 左侧列表 ----
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(300);

    // ---- 右侧详情与沙盒信息面板 ----
    auto *detailPane = new QFrame(this);
    detailPane->setProperty("role", "staticCard");
    auto *detailLayout = new QVBoxLayout(detailPane);
    detailLayout->setContentsMargins(16, 14, 16, 14);
    detailLayout->setSpacing(10);

    m_titleLabel = new QLabel(detailPane);
    QFont titleFont = m_titleLabel->font();
    titleFont.setPointSize(titleFont.pointSize() + 5);
    titleFont.setBold(true);
    m_titleLabel->setFont(titleFont);
    m_titleLabel->setWordWrap(true);

    m_metaLabel = new QLabel(detailPane);
    m_metaLabel->setProperty("role", "note");
    m_metaLabel->setWordWrap(true);

    m_descLabel = new QLabel(detailPane);
    m_descLabel->setWordWrap(true);
    m_descLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_installBtn = new QPushButton(tr("安装到侧边栏"), detailPane);
    m_installBtn->setProperty("role", "primary");
    m_toggleBtn = new QPushButton(tr("停用"), detailPane);
    m_openBtn = new QPushButton(tr("在侧边栏打开"), detailPane);
    m_exportBtn = new QPushButton(tr("导出 .vxext"), detailPane);
    m_uninstallBtn = new QPushButton(tr("卸载"), detailPane);
    m_uninstallBtn->setProperty("role", "dangerButton");

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    btnRow->addWidget(m_installBtn);
    btnRow->addWidget(m_openBtn);
    btnRow->addWidget(m_toggleBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addStretch();
    btnRow->addWidget(m_uninstallBtn);

    auto *sandboxBox = new QFrame(detailPane);
    sandboxBox->setProperty("role", "flowStatus");
    auto *sandboxLayout = new QVBoxLayout(sandboxBox);
    sandboxLayout->setContentsMargins(12, 10, 12, 10);
    sandboxLayout->setSpacing(6);
    auto *sandboxHeader = new QLabel(tr("扩展沙盒与权限声明"), sandboxBox);
    sandboxHeader->setProperty("role", "sectionTitle");
    m_sandboxLabel = new QLabel(sandboxBox);
    m_sandboxLabel->setWordWrap(true);
    m_permsLabel = new QLabel(sandboxBox);
    m_permsLabel->setWordWrap(true);
    m_permsLabel->setProperty("role", "note");
    sandboxLayout->addWidget(sandboxHeader);
    sandboxLayout->addWidget(m_sandboxLabel);
    sandboxLayout->addWidget(m_permsLabel);

    detailLayout->addWidget(m_titleLabel);
    detailLayout->addWidget(m_metaLabel);
    detailLayout->addWidget(m_descLabel);
    detailLayout->addLayout(btnRow);
    detailLayout->addWidget(sandboxBox);
    detailLayout->addStretch();

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(m_list);
    splitter->addWidget(detailPane);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);

    // ---- 底部在线源配置 + 状态 ----
    m_registryEdit = new QLineEdit(this);
    m_registryEdit->setPlaceholderText(tr("可选：自定义远程 registry.json 插件源 URL（留空使用内置市场）"));
    if (m_store)
        m_registryEdit->setText(m_store->registryUrl());

    auto *saveRegBtn = new QPushButton(tr("保存源"), this);
    m_statusLabel = new QLabel(this);
    m_statusLabel->setProperty("role", "note");
    auto *closeBtn = new QPushButton(tr("关闭"), this);

    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(6);
    bottomRow->addWidget(new QLabel(tr("插件源："), this));
    bottomRow->addWidget(m_registryEdit, 1);
    bottomRow->addWidget(saveRegBtn);
    bottomRow->addWidget(m_statusLabel);
    bottomRow->addWidget(closeBtn);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);
    root->addLayout(topRow);
    root->addWidget(splitter, 1);
    root->addLayout(bottomRow);

    connect(m_search, &QLineEdit::textChanged, this, [this] { refreshList(); });
    connect(m_categoryBox, &QComboBox::currentIndexChanged, this, [this] { refreshList(); });
    connect(m_scopeBox, &QComboBox::currentIndexChanged, this, [this] { refreshList(); });
    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *, QListWidgetItem *) {
        if (!m_suppressSelect)
            updateDetail();
    });

    connect(m_installBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::installSelected);
    connect(m_toggleBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::toggleEnabledSelected);
    connect(m_openBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::openInSidebarSelected);
    connect(m_exportBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::exportSelected);
    connect(m_uninstallBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::uninstallSelected);
    connect(importBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::importPackageFile);
    connect(newWebBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::createWebPlugin);
    connect(refreshBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::refreshRemoteCatalog);
    connect(saveRegBtn, &QPushButton::clicked, this, [this] {
        if (m_store)
            m_store->setRegistryUrl(m_registryEdit->text());
        m_statusLabel->setText(tr("已保存插件源地址"));
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    if (m_store) {
        connect(m_store, &AppPluginStore::changed, this, [this] {
            const Entry *cur = currentEntry();
            const QString keepId = cur ? cur->plugin.id : QString();
            rebuildCatalog();
            refreshList(keepId);
        });
    }

    rebuildCatalog();
    refreshList();
}

void PluginMarketplaceDialog::rebuildCatalog()
{
    m_entries.clear();
    QMap<QString, Entry> map;

    for (const AppPlugin &item : AppPluginStore::builtInCatalog())
        map.insert(item.id, Entry{item, false, true});

    for (const AppPlugin &item : std::as_const(m_remoteCatalog))
        map.insert(item.id, Entry{item, false, true});

    if (m_store) {
        for (const AppPlugin &inst : m_store->installed())
            map.insert(inst.id, Entry{inst, true, inst.enabled});
    }

    m_entries = map.values();
    std::sort(m_entries.begin(), m_entries.end(), [](const Entry &a, const Entry &b) {
        if (a.installed != b.installed)
            return a.installed > b.installed;
        return a.plugin.name.localeAwareCompare(b.plugin.name) < 0;
    });

    const QString prevCat = m_categoryBox->currentData().toString();
    m_categoryBox->blockSignals(true);
    m_categoryBox->clear();
    m_categoryBox->addItem(tr("全部分类"), QString());
    QStringList cats;
    for (const Entry &e : std::as_const(m_entries)) {
        if (!e.plugin.category.isEmpty() && !cats.contains(e.plugin.category))
            cats.append(e.plugin.category);
    }
    for (const QString &cat : cats)
        m_categoryBox->addItem(cat, cat);
    const int catIdx = m_categoryBox->findData(prevCat);
    m_categoryBox->setCurrentIndex(catIdx >= 0 ? catIdx : 0);
    m_categoryBox->blockSignals(false);
}

void PluginMarketplaceDialog::refreshList(const QString &selectId)
{
    m_suppressSelect = true;
    const QString keepId = selectId.isEmpty()
                               ? (m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString())
                               : selectId;
    const QString query = m_search->text().trimmed();
    const QString cat = m_categoryBox->currentData().toString();
    const bool onlyInstalled = (m_scopeBox->currentData().toString() == QLatin1String("installed"));

    m_list->clear();
    int selectRow = -1;
    for (const Entry &e : std::as_const(m_entries)) {
        if (onlyInstalled && !e.installed)
            continue;
        if (!cat.isEmpty() && e.plugin.category != cat)
            continue;
        if (!query.isEmpty()) {
            const QString hay = e.plugin.name + QLatin1Char(' ') + e.plugin.id + QLatin1Char(' ')
                                + e.plugin.description + QLatin1Char(' ') + e.plugin.author;
            if (!hay.contains(query, Qt::CaseInsensitive))
                continue;
        }
        const QString statusTag = e.installed ? (e.enabled ? tr("[已安装]") : tr("[已停用]")) : tr("[可安装]");
        const QString line = QStringLiteral("%1 %2  %3\n%4 · %5")
                                 .arg(e.plugin.iconGlyph, e.plugin.name, statusTag, e.plugin.category,
                                      e.plugin.author.isEmpty() ? QStringLiteral("Velix") : e.plugin.author);
        auto *item = new QListWidgetItem(line, m_list);
        item->setData(Qt::UserRole, e.plugin.id);
        if (e.plugin.id == keepId)
            selectRow = m_list->count() - 1;
    }
    if (selectRow >= 0)
        m_list->setCurrentRow(selectRow);
    else if (m_list->count() > 0)
        m_list->setCurrentRow(0);
    m_suppressSelect = false;
    updateDetail();
}

const PluginMarketplaceDialog::Entry *PluginMarketplaceDialog::currentEntry() const
{
    if (!m_list->currentItem())
        return nullptr;
    const QString id = m_list->currentItem()->data(Qt::UserRole).toString();
    for (const Entry &e : m_entries) {
        if (e.plugin.id == id)
            return &e;
    }
    return nullptr;
}

void PluginMarketplaceDialog::updateDetail()
{
    const Entry *e = currentEntry();
    if (!e) {
        m_titleLabel->setText(tr("未选择插件"));
        m_metaLabel->clear();
        m_descLabel->setText(tr("请从左侧选择或搜索一个插件，也可以点击上方「导入 .vxext…」或「新建网页插件…」。"));
        m_sandboxLabel->clear();
        m_permsLabel->clear();
        m_installBtn->hide();
        m_toggleBtn->hide();
        m_openBtn->hide();
        m_exportBtn->hide();
        m_uninstallBtn->hide();
        return;
    }

    const AppPlugin &p = e->plugin;
    m_titleLabel->setText(QStringLiteral("%1  %2").arg(p.iconGlyph, p.name));
    const QString kindText = p.isWebApp() ? tr("独立沙盒网页应用 (%1)").arg(p.url) : tr("本地离线扩展应用");
    m_metaLabel->setText(tr("ID：%1  |  版本：%2  |  作者：%3  |  分类：%4\n载体：%5")
                             .arg(p.id, p.version, p.author.isEmpty() ? QStringLiteral("-") : p.author, p.category, kindText));
    m_descLabel->setText(p.description.isEmpty() ? tr("暂无简介") : p.description);

    const bool hasHw = p.permissions.contains(QStringLiteral("channels:read"))
                       || p.permissions.contains(QStringLiteral("device:send"));
    const QString sessionMode = (p.persistentSession && p.permissions.contains(QStringLiteral("session:persist")))
                                    ? tr("独立持久化沙盒（Cookie 与存储按插件 ID 隔离，不与主浏览器/其他插件混用）")
                                    : tr("无痕临时沙盒（关闭即不保留登录 Cookie）");
    const QString hwMode = hasHw ? tr("已授权访问指定硬件/通道接口") : tr("零硬件访问权限（彻底隔离串口/设备指令与波形数据）");
    m_sandboxLabel->setText(QStringLiteral("• %1\n• %2").arg(sessionMode, hwMode));

    QStringList permLines;
    for (const QString &perm : p.permissions)
        permLines.append(QStringLiteral("✓ %1").arg(AppPlugin::permissionLabel(perm)));
    if (permLines.isEmpty())
        permLines.append(tr("✓ 仅纯界面展示（无敏感权限）"));
    m_permsLabel->setText(permLines.join(QLatin1Char('\n')));

    m_installBtn->setVisible(!e->installed);
    m_toggleBtn->setVisible(e->installed);
    m_toggleBtn->setText(e->enabled ? tr("停用") : tr("启用"));
    m_openBtn->setVisible(e->installed);
    m_exportBtn->setVisible(e->installed);
    m_uninstallBtn->setVisible(e->installed);
}

bool PluginMarketplaceDialog::confirmPermissions(const AppPlugin &plugin)
{
    bool hasRisk = false;
    QStringList lines;
    for (const QString &perm : plugin.permissions) {
        if (AppPlugin::isDangerousPermission(perm))
            hasRisk = true;
        lines.append(QStringLiteral("• %1").arg(AppPlugin::permissionLabel(perm)));
    }
    if (!hasRisk)
        return true;

    QString msg = tr("确定安装侧边栏插件「%1」（%2）吗？\n\n该插件运行在独立沙盒中，申请以下权限：\n%3")
                      .arg(plugin.name, plugin.id, lines.join(QLatin1Char('\n')));
    if (!plugin.allowedDomains.isEmpty())
        msg += tr("\n\n限定访问域名：%1").arg(plugin.allowedDomains.join(QStringLiteral(", ")));

    QMessageBox box(QMessageBox::Question, tr("确认安装应用插件"), msg, QMessageBox::NoButton, this);
    QPushButton *yesBtn = box.addButton(tr("允许并安装"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.exec();
    return box.clickedButton() == yesBtn;
}

void PluginMarketplaceDialog::installSelected()
{
    const Entry *e = currentEntry();
    if (!e || !m_store)
        return;
    const AppPlugin candidate = e->plugin;
    if (!confirmPermissions(candidate))
        return;

    QString error;
    m_statusLabel->setText(tr("正在安装 %1…").arg(candidate.name));
    if (!m_store->installFromRemote(candidate, &error)) {
        m_statusLabel->clear();
        QMessageBox::warning(this, tr("安装失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已安装插件「%1」，已挂载到侧边栏").arg(candidate.name));
}

void PluginMarketplaceDialog::toggleEnabledSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || !m_store)
        return;
    QString error;
    if (!m_store->setEnabled(e->plugin.id, !e->enabled, &error)) {
        QMessageBox::warning(this, tr("操作失败"), error);
        return;
    }
    m_statusLabel->setText(e->enabled ? tr("已停用「%1」").arg(e->plugin.name)
                                      : tr("已启用「%1」").arg(e->plugin.name));
}

void PluginMarketplaceDialog::openInSidebarSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || !m_store)
        return;
    const QString id = e->plugin.id;
    if (!e->enabled) {
        QString error;
        if (!m_store->setEnabled(id, true, &error)) {
            QMessageBox::warning(this, tr("启用失败"), error);
            return;
        }
    }
    emit openPluginInSidebarRequested(id);
}

void PluginMarketplaceDialog::exportSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || !m_store)
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出应用插件"), e->plugin.id + QStringLiteral(".vxext"), tr("Velix 扩展插件 (*.vxext)"));
    if (path.isEmpty())
        return;
    QString error;
    if (!m_store->exportPackage(e->plugin.id, path, &error)) {
        QMessageBox::warning(this, tr("导出失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已导出到：%1").arg(QDir::toNativeSeparators(path)));
}

void PluginMarketplaceDialog::uninstallSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || !m_store)
        return;
    if (QMessageBox::question(this, tr("卸载插件"),
                              tr("确定卸载插件「%1」吗？其本地状态与扩展文件将被移除。").arg(e->plugin.name))
        != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!m_store->uninstall(e->plugin.id, &error)) {
        QMessageBox::warning(this, tr("卸载失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已卸载插件「%1」").arg(e->plugin.name));
}

void PluginMarketplaceDialog::importPackageFile()
{
    if (!m_store)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("导入 .vxext 应用插件"), QString(), tr("Velix 扩展插件 (*.vxext);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    AppPlugin parsed;
    QMap<QString, QByteArray> extra;
    QString error;
    if (!AppPluginStore::parsePackage(path, &parsed, &extra, &error)) {
        QMessageBox::warning(this, tr("导入失败"), error);
        return;
    }
    if (!confirmPermissions(parsed))
        return;
    if (!m_store->installOrUpdate(parsed, extra, &error)) {
        QMessageBox::warning(this, tr("导入失败"), error);
        return;
    }
    rebuildCatalog();
    refreshList(parsed.id);
    m_statusLabel->setText(tr("已导入并安装：%1").arg(parsed.name));
}

void PluginMarketplaceDialog::createWebPlugin()
{
    if (!m_store)
        return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("新建侧边栏网页插件"));
    auto *idEdit = new QLineEdit(&dlg);
    idEdit->setPlaceholderText(tr("例如: feishu-docs（小写字母/数字/-）"));
    auto *nameEdit = new QLineEdit(&dlg);
    nameEdit->setPlaceholderText(tr("例如: 飞书文档"));
    auto *urlEdit = new QLineEdit(&dlg);
    urlEdit->setPlaceholderText(QStringLiteral("https://..."));
    auto *glyphEdit = new QLineEdit(QStringLiteral("🌐"), &dlg);
    auto *uaCombo = new QComboBox(&dlg);
    uaCombo->addItem(tr("移动端自适应视图（适合窄侧边栏）"), QStringLiteral("mobile"));
    uaCombo->addItem(tr("桌面端完整视图"), QStringLiteral("desktop"));
    auto *persistBox = new QCheckBox(tr("独立持久化登录态 Cookie"), &dlg);
    persistBox->setChecked(true);

    auto *form = new QFormLayout(&dlg);
    form->addRow(tr("插件 ID:"), idEdit);
    form->addRow(tr("显示名称:"), nameEdit);
    form->addRow(tr("目标网址:"), urlEdit);
    form->addRow(tr("图标符号:"), glyphEdit);
    form->addRow(tr("默认视图:"), uaCombo);
    form->addRow(QString(), persistBox);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    AppPlugin p;
    p.id = idEdit->text().trimmed();
    p.name = nameEdit->text().trimmed();
    p.shortTitle = p.name.left(4);
    p.url = QUrl::fromUserInput(urlEdit->text().trimmed()).toString();
    p.iconGlyph = glyphEdit->text().trimmed().isEmpty() ? QStringLiteral("🌐") : glyphEdit->text().trimmed();
    p.category = tr("自定义网页");
    p.author = tr("用户自建");
    p.description = tr("自定义独立沙盒侧边栏网页：%1").arg(p.url);
    p.kind = QStringLiteral("web_app");
    p.userAgent = uaCombo->currentData().toString();
    p.persistentSession = persistBox->isChecked();
    p.showNavBar = true;
    p.permissions = {QStringLiteral("network")};
    if (p.persistentSession)
        p.permissions.append(QStringLiteral("session:persist"));

    QString error;
    if (!m_store->installOrUpdate(p, {}, &error)) {
        QMessageBox::warning(this, tr("创建失败"), error);
        return;
    }
    rebuildCatalog();
    refreshList(p.id);
    m_statusLabel->setText(tr("已创建并安装网页插件：%1").arg(p.name));
}

void PluginMarketplaceDialog::refreshRemoteCatalog()
{
    if (!m_store)
        return;
    const QString url = m_registryEdit->text().trimmed();
    if (url.isEmpty()) {
        QMessageBox::information(this, tr("未填写远程源"),
                                 tr("请先在下方「插件源」输入远程 registry.json 地址，或直接安装内置精选与本地 .vxext 插件。"));
        return;
    }
    m_store->setRegistryUrl(url);
    m_statusLabel->setText(tr("正在拉取在线源…"));
    QList<AppPlugin> remote;
    QString error;
    if (!m_store->fetchRemoteCatalog(url, &remote, &error)) {
        m_statusLabel->clear();
        QMessageBox::warning(this, tr("刷新失败"), error);
        return;
    }
    m_remoteCatalog = remote;
    rebuildCatalog();
    refreshList();
    m_statusLabel->setText(tr("已加载 %1 个在线源插件").arg(remote.size()));
}

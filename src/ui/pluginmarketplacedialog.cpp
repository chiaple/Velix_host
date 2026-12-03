#include "ui/pluginmarketplacedialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#include "data/extensionhost.h"
#include "ui/theme.h"

namespace {

constexpr qint64 kMaxRemotePackageBytes = 32LL * 1024 * 1024;

constexpr int kRoleId = Qt::UserRole;
constexpr int kRoleTitle = Qt::UserRole + 1;
constexpr int kRoleSubtitle = Qt::UserRole + 2;
constexpr int kRoleBadgeText = Qt::UserRole + 3;
constexpr int kRoleBadgeKind = Qt::UserRole + 4;  // 0 可安装, 1 内置, 2 已安装, 3 已停用, 4 加载失败
constexpr int kRoleIconGlyph = Qt::UserRole + 5;
constexpr int kRoleIconPath = Qt::UserRole + 6;

QString categoryOfManifest(const Extension::Manifest &m, const QString &explicitCategory = QString())
{
    if (!explicitCategory.isEmpty())
        return explicitCategory;
    if (!m.contributes.protocols.isEmpty() || !m.contributes.flowSteps.isEmpty() || !m.contributes.functions.isEmpty())
        return QStringLiteral("协议与自动化");
    if (!m.contributes.tiles.isEmpty())
        return QStringLiteral("工作台控件");
    if (!m.contributes.commands.isEmpty())
        return QStringLiteral("命令工具");
    if (!m.contributes.sidebarViews.isEmpty())
        return QStringLiteral("侧边栏面板");
    return QStringLiteral("其他扩展");
}

QString iconOfManifest(const Extension::Manifest &m)
{
    for (const Extension::SidebarView &v : m.contributes.sidebarViews) {
        if (!v.icon.isEmpty() && v.icon.size() <= 2)
            return v.icon;
    }
    if (!m.contributes.protocols.isEmpty() || !m.contributes.flowSteps.isEmpty())
        return QStringLiteral("🧭");
    if (!m.contributes.tiles.isEmpty())
        return QStringLiteral("🎛");
    if (!m.contributes.commands.isEmpty())
        return QStringLiteral("⚡");
    return QStringLiteral("🧩");
}

QString formatContributes(const Extension::Contributes &c)
{
    QStringList lines;
    if (!c.commands.isEmpty()) {
        QStringList items;
        for (const auto &cmd : c.commands)
            items.append(cmd.title);
        lines.append(QObject::tr("• 命令（%1）：%2").arg(c.commands.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.sidebarViews.isEmpty()) {
        QStringList items;
        for (const auto &v : c.sidebarViews)
            items.append(v.title);
        lines.append(QObject::tr("• 侧边栏面板（%1）：%2").arg(c.sidebarViews.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.tiles.isEmpty()) {
        QStringList items;
        for (const auto &t : c.tiles)
            items.append(t.title);
        lines.append(QObject::tr("• 工作台控件（%1）：%2").arg(c.tiles.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.protocols.isEmpty()) {
        QStringList items;
        for (const auto &p : c.protocols)
            items.append(p.title);
        lines.append(QObject::tr("• 脚本协议（%1）：%2").arg(c.protocols.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.flowSteps.isEmpty()) {
        QStringList items;
        for (const auto &s : c.flowSteps)
            items.append(s.title);
        lines.append(QObject::tr("• 流程步骤（%1）：%2").arg(c.flowSteps.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.functions.isEmpty()) {
        QStringList items;
        for (const auto &f : c.functions)
            items.append(f.title);
        lines.append(QObject::tr("• Function（%1）：%2").arg(c.functions.size()).arg(items.join(QStringLiteral("、"))));
    }
    if (!c.configuration.isEmpty())
        lines.append(QObject::tr("• 配置项：%1 项").arg(c.configuration.size()));
    if (!c.statusBar.isEmpty())
        lines.append(QObject::tr("• 状态栏项：%1 项").arg(c.statusBar.size()));
    if (!c.keybindings.isEmpty())
        lines.append(QObject::tr("• 快捷键：%1 条").arg(c.keybindings.size()));
    if (lines.isEmpty())
        lines.append(QObject::tr("• 无声明贡献项（仅后台扩展脚本）"));
    return lines.join(QLatin1Char('\n'));
}

bool downloadPackageJson(const QUrl &url, const QString &expectedSha256, QJsonObject *outPkg, QString *error)
{
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        if (error)
            *error = QObject::tr("仅支持 http/https 地址：%1").arg(url.toString());
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "VelixHost/1.0");
    QNetworkReply *reply = nam.get(req);
    if (!reply) {
        if (error)
            *error = QObject::tr("无法创建网络请求");
        return false;
    }

    bool timedOut = false;
    bool tooLarge = false;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&](qint64 rec, qint64 tot) {
        if (rec > kMaxRemotePackageBytes || tot > kMaxRemotePackageBytes) {
            tooLarge = true;
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(15000);
    loop.exec();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    const QByteArray raw = (timedOut || tooLarge) ? QByteArray() : reply->readAll();
    reply->deleteLater();

    if (timedOut) {
        if (error)
            *error = QObject::tr("下载扩展超时");
        return false;
    }
    if (tooLarge) {
        if (error)
            *error = QObject::tr("扩展包体积超过 32MB 上限");
        return false;
    }
    if (netErr != QNetworkReply::NoError || (status >= 400 && status != 0)) {
        if (error)
            *error = QObject::tr("下载失败：%1").arg(errStr);
        return false;
    }

    if (!expectedSha256.trimmed().isEmpty()) {
        const QString actual = QString::fromLatin1(
            QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex()).toLower();
        if (actual != expectedSha256.trimmed().toLower()) {
            if (error)
                *error = QObject::tr("扩展包校验失败（SHA-256 不匹配）");
            return false;
        }
    }

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QObject::tr("下载的扩展包损坏：%1").arg(pe.errorString());
        return false;
    }
    if (outPkg)
        *outPkg = doc.object();
    return true;
}

class ExtensionListDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return QSize(option.rect.width(), 68);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (!painter || !index.isValid())
            return;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        const int badgeKind = index.data(kRoleBadgeKind).toInt();
        const bool disabled = (badgeKind == 3);

        const QRectF card = QRectF(option.rect).adjusted(2.0, 3.0, -2.0, -3.0);

        const QColor surfaceBg = Theme::color(QStringLiteral("surfaceBg"));
        const QColor buttonBg = Theme::color(QStringLiteral("buttonBg"));
        const QColor borderColor = Theme::color(QStringLiteral("border"));
        const QColor cardBorder = Theme::color(QStringLiteral("cardBorder"));
        const QColor buttonBorder = Theme::color(QStringLiteral("buttonBorder"));
        const QColor textColor = Theme::color(QStringLiteral("text"));
        const QColor mutedColor = Theme::color(QStringLiteral("mutedText"));
        const QColor accentColor = Theme::color(QStringLiteral("accent"));
        const QColor accentSoft = Theme::color(QStringLiteral("accentSoft"));
        const QColor successColor = Theme::color(QStringLiteral("success"));
        const QColor successSoft = Theme::color(QStringLiteral("successSoft"));
        const QColor dangerColor = Theme::color(QStringLiteral("danger"));
        const QColor dangerSoft = Theme::color(QStringLiteral("dangerSoft"));

        if (selected) {
            painter->setBrush(accentSoft);
            QColor selBorder = accentColor;
            selBorder.setAlpha(140);
            painter->setPen(QPen(selBorder, 1.0));
            painter->drawRoundedRect(card, 8.0, 8.0);

            const QRectF bar(card.left() + 4.0, card.top() + 12.0, 3.0, card.height() - 24.0);
            painter->setPen(Qt::NoPen);
            painter->setBrush(accentColor);
            painter->drawRoundedRect(bar, 1.5, 1.5);
        } else if (hovered) {
            painter->setBrush(buttonBg);
            painter->setPen(QPen(cardBorder, 1.0));
            painter->drawRoundedRect(card, 8.0, 8.0);
        }

        // 左侧统一 36x36 圆角图标容器
        const QRectF iconRect(card.left() + 14.0, card.center().y() - 18.0, 36.0, 36.0);
        QColor iconBg = buttonBg;
        if (selected) {
            iconBg = surfaceBg;
            iconBg.setAlpha(180);
        }
        painter->setBrush(iconBg);
        painter->setPen(QPen(cardBorder, 1.0));
        painter->drawRoundedRect(iconRect, 8.0, 8.0);

        bool drewIconFile = false;
        const QString iconPath = index.data(kRoleIconPath).toString();
        if (!iconPath.isEmpty()) {
            const QIcon ic(iconPath);
            if (!ic.isNull()) {
                const QPixmap pm = ic.pixmap(QSize(22, 22));
                if (!pm.isNull()) {
                    const QRect target(qRound(iconRect.center().x() - 11.0),
                                       qRound(iconRect.center().y() - 11.0),
                                       22, 22);
                    painter->drawPixmap(target, pm);
                    drewIconFile = true;
                }
            }
        }
        if (!drewIconFile) {
            QFont glyphFont = option.font;
            glyphFont.setPointSizeF(16.0);
            painter->setFont(glyphFont);
            painter->setPen(textColor);
            painter->drawText(iconRect, Qt::AlignCenter, index.data(kRoleIconGlyph).toString());
        }

        const qreal textLeft = iconRect.right() + 12.0;
        const qreal rightPad = card.right() - 12.0;

        // 未选中且未悬停的底部分隔线对齐文字起点
        if (!selected && !hovered) {
            QColor sep = borderColor;
            sep.setAlpha(120);
            painter->setPen(QPen(sep, 1.0));
            painter->drawLine(QPointF(textLeft, option.rect.bottom() - 0.5),
                              QPointF(card.right() - 6.0, option.rect.bottom() - 0.5));
        }

        const qreal basePt = option.font.pointSizeF() > 0 ? option.font.pointSizeF() : 13.0;

        // 右侧状态胶囊
        const QString badgeText = index.data(kRoleBadgeText).toString();
        QFont badgeFont = option.font;
        badgeFont.setPointSizeF(qMax(9.5, basePt - 2.0));
        badgeFont.setWeight(QFont::Medium);
        const QFontMetricsF badgeFm(badgeFont);
        const qreal badgeW = badgeText.isEmpty() ? 0.0 : (badgeFm.horizontalAdvance(badgeText) + 16.0);
        const qreal badgeH = 20.0;
        const QRectF badgeRect(rightPad - badgeW, card.top() + 10.0, badgeW, badgeH);

        if (badgeW > 0.0) {
            QColor bg = Qt::transparent;
            QColor bd = Qt::transparent;
            QColor fg = mutedColor;
            if (badgeKind == 1) {  // 内置
                if (Theme::isDark()) {
                    bg = accentColor;
                    bg.setAlpha(36);
                    fg = accentColor.lighter(135);
                } else {
                    bg = accentSoft;
                    fg = accentColor;
                }
                bd = accentColor;
                bd.setAlpha(95);
            } else if (badgeKind == 2) {  // 已安装
                bg = successSoft;
                fg = successColor;
            } else if (badgeKind == 3) {  // 已停用
                bg = buttonBg;
                fg = mutedColor;
            } else if (badgeKind == 4) {  // 加载失败
                bg = dangerSoft;
                fg = dangerColor;
            } else {  // 可安装
                bd = buttonBorder;
                fg = mutedColor;
            }

            painter->setBrush(bg);
            painter->setPen(bd.alpha() > 0 ? QPen(bd, 1.0) : Qt::NoPen);
            painter->drawRoundedRect(badgeRect, 10.0, 10.0);

            painter->setFont(badgeFont);
            painter->setPen(fg);
            painter->drawText(badgeRect, Qt::AlignCenter, badgeText);
        }

        // 第一行：清晰大标题
        QFont titleFont = option.font;
        titleFont.setPointSizeF(basePt + 1.5);
        titleFont.setWeight(QFont::DemiBold);
        const QFontMetricsF titleFm(titleFont);
        const qreal titleRight = badgeW > 0.0 ? (badgeRect.left() - 8.0) : rightPad;
        const qreal titleAvailW = qMax(24.0, titleRight - textLeft);
        const QString titleText = titleFm.elidedText(index.data(kRoleTitle).toString(),
                                                     Qt::ElideRight,
                                                     titleAvailW);
        const QRectF titleRect(textLeft, card.top() + 9.0, titleAvailW, 22.0);
        painter->setFont(titleFont);
        painter->setPen(disabled ? mutedColor : textColor);
        painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, titleText);

        // 第二行：分类 · 发布者 · 版本号
        QFont subFont = option.font;
        subFont.setPointSizeF(qMax(10.0, basePt - 1.2));
        subFont.setWeight(QFont::Normal);
        const QFontMetricsF subFm(subFont);
        const qreal subAvailW = qMax(24.0, rightPad - textLeft);
        const QString subText = subFm.elidedText(index.data(kRoleSubtitle).toString(),
                                                 Qt::ElideRight,
                                                 subAvailW);
        const QRectF subRect(textLeft, card.top() + 34.0, subAvailW, 18.0);
        painter->setFont(subFont);
        painter->setPen(mutedColor);
        painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter, subText);

        painter->restore();
    }
};

} // namespace

PluginMarketplaceDialog::PluginMarketplaceDialog(AppPluginStore *store,
                                                 const ExtensionManagerContext &context,
                                                 QWidget *parent)
    : QDialog(parent)
    , m_store(store)
    , m_context(context)
{
    setWindowTitle(tr("Velix 扩展管理与市场"));
    resize(1080, 700);
    setMinimumSize(840, 540);

    // ---- 顶部搜索与操作栏 ----
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(tr("搜索扩展名称、ID、功能或发布者…"));
    m_search->setClearButtonEnabled(true);

    m_categoryBox = new QComboBox(this);
    m_scopeBox = new QComboBox(this);
    m_scopeBox->addItem(tr("全部"), QStringLiteral("all"));
    m_scopeBox->addItem(tr("已安装与内置"), QStringLiteral("installed"));
    m_scopeBox->addItem(tr("推荐市场"), QStringLiteral("market"));

    auto *refreshBtn = new QPushButton(tr("刷新在线源"), this);
    auto *importBtn = new QPushButton(tr("导入与目录"), this);
    auto *importMenu = new QMenu(importBtn);
    importMenu->addAction(tr("安装 .vxext 扩展包…"), this, &PluginMarketplaceDialog::importPackageFile);
    importMenu->addAction(tr("从本地扩展目录安装…"), this, &PluginMarketplaceDialog::installFromLocalFolder);
    importMenu->addSeparator();
    importMenu->addAction(tr("新建多文件扩展项目（含 velix-host.d.ts）…"),
                          this, &PluginMarketplaceDialog::createStarterExtensionProject);
    importMenu->addAction(tr("生成 / 刷新 velix-host.d.ts（VS Code 智能补全）"),
                          this, &PluginMarketplaceDialog::generateHostTypeDefinitions);
    importMenu->addSeparator();
    importMenu->addAction(tr("打开扩展目录"), this, [this] {
        const QString dir = extensionsDir();
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    importMenu->addAction(tr("重新加载全部扩展"), this, [this] {
        reloadHostAndList();
        m_statusLabel->setText(tr("已重新扫描并加载扩展"));
    });
    importBtn->setMenu(importMenu);

    auto *newWebBtn = new QPushButton(tr("新建网页扩展…"), this);
    newWebBtn->setToolTip(tr("创建独立沙盒网页扩展（#9 contributes.sidebarViews），挂载到右上角快速打开"));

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
    m_list->setObjectName(QStringLiteral("extensionCatalogList"));
    m_list->setMinimumWidth(340);
    m_list->setItemDelegate(new ExtensionListDelegate(m_list));
    m_list->setMouseTracking(true);
    m_list->setUniformItemSizes(true);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(Theme::notifier(), &Theme::Notifier::changed, m_list, [this] {
        m_list->viewport()->update();
    });

    // ---- 右侧详情面板 ----
    auto *detailScroll = new QScrollArea(this);
    detailScroll->setWidgetResizable(true);
    detailScroll->setFrameShape(QFrame::NoFrame);

    auto *detailPane = new QFrame(detailScroll);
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

    m_installBtn = new QPushButton(tr("安装扩展"), detailPane);
    m_installBtn->setProperty("role", "primary");
    m_openBtn = new QPushButton(tr("打开面板"), detailPane);
    m_toggleBtn = new QPushButton(tr("停用"), detailPane);
    m_exportBtn = new QPushButton(tr("导出 .vxext"), detailPane);
    m_openDirBtn = new QPushButton(tr("打开目录"), detailPane);
    m_uninstallBtn = new QPushButton(tr("卸载"), detailPane);
    m_uninstallBtn->setProperty("role", "dangerButton");

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    btnRow->addWidget(m_installBtn);
    btnRow->addWidget(m_openBtn);
    btnRow->addWidget(m_toggleBtn);
    btnRow->addWidget(m_exportBtn);
    btnRow->addWidget(m_openDirBtn);
    btnRow->addStretch();
    btnRow->addWidget(m_uninstallBtn);

    auto *contribBox = new QFrame(detailPane);
    contribBox->setProperty("role", "flowStatus");
    auto *contribLayout = new QVBoxLayout(contribBox);
    contribLayout->setContentsMargins(12, 10, 12, 10);
    contribLayout->setSpacing(6);
    auto *contribHeader = new QLabel(tr("提供的扩展能力（Contributes）"), contribBox);
    contribHeader->setProperty("role", "sectionTitle");
    m_contributesLabel = new QLabel(contribBox);
    m_contributesLabel->setWordWrap(true);
    m_contributesLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    contribLayout->addWidget(contribHeader);
    contribLayout->addWidget(m_contributesLabel);

    m_configBox = new QFrame(detailPane);
    m_configBox->setProperty("role", "flowStatus");
    auto *configOuter = new QVBoxLayout(m_configBox);
    configOuter->setContentsMargins(12, 10, 12, 10);
    configOuter->setSpacing(8);
    auto *configHeaderRow = new QHBoxLayout;
    auto *configHeader = new QLabel(tr("扩展配置（Configuration）"), m_configBox);
    configHeader->setProperty("role", "sectionTitle");
    auto *resetConfigBtn = new QPushButton(tr("恢复默认"), m_configBox);
    resetConfigBtn->setProperty("size", "small");
    connect(resetConfigBtn, &QPushButton::clicked, this, [this] {
        const Entry *e = currentEntry();
        if (!e || !m_context.host || !m_context.host->find(e->manifest.id))
            return;
        for (const Extension::Setting &s : e->manifest.contributes.configuration)
            m_context.host->updateConfiguration(e->manifest.id, s.key, QJsonValue::Null);
        rebuildConfigForm(e);
        m_statusLabel->setText(tr("已恢复「%1」的默认配置").arg(e->manifest.name));
    });
    configHeaderRow->addWidget(configHeader);
    configHeaderRow->addStretch();
    configHeaderRow->addWidget(resetConfigBtn);
    m_configForm = new QFormLayout;
    m_configForm->setSpacing(6);
    configOuter->addLayout(configHeaderRow);
    configOuter->addLayout(m_configForm);
    m_configBox->setVisible(false);

    auto *sandboxBox = new QFrame(detailPane);
    sandboxBox->setProperty("role", "flowStatus");
    auto *sandboxLayout = new QVBoxLayout(sandboxBox);
    sandboxLayout->setContentsMargins(12, 10, 12, 10);
    sandboxLayout->setSpacing(6);
    auto *sandboxHeader = new QLabel(tr("权限与沙盒隔离"), sandboxBox);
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
    detailLayout->addWidget(contribBox);
    detailLayout->addWidget(m_configBox);
    detailLayout->addWidget(sandboxBox);
    detailLayout->addStretch();

    detailScroll->setWidget(detailPane);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setHandleWidth(8);
    splitter->addWidget(m_list);
    splitter->addWidget(detailScroll);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({360, 720});

    // ---- 底部在线源配置 + 状态 ----
    m_registryEdit = new QLineEdit(this);
    m_registryEdit->setPlaceholderText(tr("可选：自定义远程 registry.json 扩展源 URL（留空使用内置推荐）"));
    if (m_store)
        m_registryEdit->setText(m_store->registryUrl());

    auto *saveRegBtn = new QPushButton(tr("保存源"), this);
    m_statusLabel = new QLabel(this);
    m_statusLabel->setProperty("role", "note");
    auto *closeBtn = new QPushButton(tr("关闭"), this);

    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(6);
    bottomRow->addWidget(new QLabel(tr("扩展源："), this));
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
    connect(m_openBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::openInSidebarSelected);
    connect(m_toggleBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::toggleEnabledSelected);
    connect(m_exportBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::exportSelected);
    connect(m_openDirBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::openFolderSelected);
    connect(m_uninstallBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::uninstallSelected);
    connect(newWebBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::createWebExtension);
    connect(refreshBtn, &QPushButton::clicked, this, &PluginMarketplaceDialog::refreshRemoteCatalog);
    connect(saveRegBtn, &QPushButton::clicked, this, [this] {
        if (m_store)
            m_store->setRegistryUrl(m_registryEdit->text());
        m_statusLabel->setText(tr("已保存扩展源地址"));
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    if (m_context.host) {
        connect(m_context.host, &Extension::Host::stateChanged, this, [this](const QString &id) {
            if (const Entry *cur = currentEntry(); cur && cur->manifest.id == id)
                updateDetail();
        });
    }

    rebuildCatalog();
    refreshList();
}

QString PluginMarketplaceDialog::extensionsDir() const
{
    if (!m_context.extensionsDir.trimmed().isEmpty())
        return m_context.extensionsDir;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/extensions");
}

void PluginMarketplaceDialog::reloadHostAndList(const QString &selectId)
{
    if (m_context.reloadExtensions)
        m_context.reloadExtensions();
    rebuildCatalog();
    refreshList(selectId);
}

void PluginMarketplaceDialog::rebuildCatalog()
{
    m_entries.clear();
    QMap<QString, Entry> map;

    for (const Extension::CatalogItem &item : Extension::builtInMarketplaceItems()) {
        Entry e;
        e.manifest = item.manifest;
        e.files = item.files;
        e.category = categoryOfManifest(item.manifest, item.category);
        e.downloadUrl = item.downloadUrl;
        e.sha256 = item.sha256;
        map.insert(e.manifest.id, e);
    }

    for (const Extension::CatalogItem &item : std::as_const(m_remoteCatalog)) {
        Entry e;
        e.manifest = item.manifest;
        e.files = item.files;
        e.category = categoryOfManifest(item.manifest, item.category);
        e.downloadUrl = item.downloadUrl;
        e.sha256 = item.sha256;
        map.insert(e.manifest.id, e);
    }

    QList<Extension::Manifest> discovered;
    if (m_context.loadedExtensions) {
        discovered = m_context.loadedExtensions();
    } else {
        Extension::Catalog fallback;
        fallback.loadFolder(extensionsDir());
        Extension::Catalog builtIn;
        builtIn.loadFolder(QStringLiteral(":/extensions"));
        for (const Extension::Manifest &m : builtIn.extensions()) {
            if (!fallback.find(m.id))
                fallback.add(m);
        }
        discovered = fallback.extensions();
    }

    for (const Extension::Manifest &m : std::as_const(discovered)) {
        Entry e = map.value(m.id);
        e.manifest = m;
        e.category = categoryOfManifest(m, e.category);
        e.installed = true;
        e.builtIn = Extension::isBuiltIn(m);
        e.disabled = Extension::isDisabled(m.id);
        e.hasLoadError = false;
        e.loadErrorText.clear();
        map.insert(m.id, e);
    }

    if (m_context.loadProblems) {
        const auto problems = m_context.loadProblems();
        for (int i = 0; i < problems.size(); ++i) {
            const auto &prob = problems.at(i);
            const QString folderName = QFileInfo(prob.source).fileName();
            const QString key = QStringLiteral("__problem__%1__%2").arg(i).arg(folderName);
            Entry e;
            e.manifest.id = folderName;
            e.manifest.name = folderName.isEmpty() ? tr("损坏的扩展") : folderName;
            e.manifest.version = QStringLiteral("-");
            e.manifest.dirPath = prob.source;
            e.category = tr("加载异常");
            e.installed = true;
            e.builtIn = prob.source.startsWith(QLatin1String(":/"));
            e.hasLoadError = true;
            e.loadErrorText = prob.errors.join(QLatin1Char('\n'));
            map.insert(key, e);
        }
    }

    m_entries = map.values();
    std::sort(m_entries.begin(), m_entries.end(), [](const Entry &a, const Entry &b) {
        if (a.hasLoadError != b.hasLoadError)
            return a.hasLoadError > b.hasLoadError;
        if (a.installed != b.installed)
            return a.installed > b.installed;
        if (a.builtIn != b.builtIn)
            return a.builtIn > b.builtIn;
        return a.manifest.name.localeAwareCompare(b.manifest.name) < 0;
    });

    const QString prevCat = m_categoryBox->currentData().toString();
    m_categoryBox->blockSignals(true);
    m_categoryBox->clear();
    m_categoryBox->addItem(tr("全部分类"), QString());
    QStringList cats;
    for (const Entry &e : std::as_const(m_entries)) {
        if (!e.category.isEmpty() && !cats.contains(e.category))
            cats.append(e.category);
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
    const QString scope = m_scopeBox->currentData().toString();

    m_list->clear();
    int selectRow = -1;
    for (const Entry &e : std::as_const(m_entries)) {
        if (scope == QLatin1String("installed") && !e.installed)
            continue;
        if (scope == QLatin1String("market") && e.installed)
            continue;
        if (!cat.isEmpty() && e.category != cat)
            continue;
        if (!query.isEmpty()) {
            const QString hay = e.manifest.name + QLatin1Char(' ') + e.manifest.id + QLatin1Char(' ')
                                + e.manifest.description + QLatin1Char(' ') + e.manifest.publisher;
            if (!hay.contains(query, Qt::CaseInsensitive))
                continue;
        }

        QString statusTag;
        int badgeKind = 0;
        if (e.hasLoadError) {
            statusTag = tr("加载失败");
            badgeKind = 4;
        } else if (e.installed) {
            if (e.disabled) {
                statusTag = tr("已停用");
                badgeKind = 3;
            } else if (e.builtIn) {
                statusTag = tr("内置");
                badgeKind = 1;
            } else {
                statusTag = tr("已安装");
                badgeKind = 2;
            }
        } else {
            statusTag = tr("可安装");
            badgeKind = 0;
        }

        const QString pub = e.manifest.publisher.isEmpty() ? QStringLiteral("velix") : e.manifest.publisher;
        const QString ver = e.manifest.version.trimmed().isEmpty() ? QStringLiteral("1.0.0") : e.manifest.version;
        const QString subtitle = (ver == QLatin1String("-"))
                                     ? QStringLiteral("%1 · %2").arg(e.category, pub)
                                     : QStringLiteral("%1 · %2 · v%3").arg(e.category, pub, ver);

        QString iconAbs;
        if (!e.manifest.dirPath.isEmpty() && !e.manifest.contributes.sidebarViews.isEmpty()) {
            const QString iconRel = e.manifest.contributes.sidebarViews.first().icon;
            if (iconRel.contains(QLatin1Char('.'))) {
                const QString candidate = QDir(e.manifest.dirPath).filePath(iconRel);
                if (QFileInfo::exists(candidate))
                    iconAbs = candidate;
            }
        }

        auto *item = new QListWidgetItem(m_list);
        item->setData(kRoleId, e.manifest.id);
        item->setData(kRoleTitle, e.manifest.name);
        item->setData(kRoleSubtitle, subtitle);
        item->setData(kRoleBadgeText, statusTag);
        item->setData(kRoleBadgeKind, badgeKind);
        item->setData(kRoleIconGlyph, iconOfManifest(e.manifest));
        item->setData(kRoleIconPath, iconAbs);
        item->setToolTip(QStringLiteral("%1 (%2)\n%3").arg(e.manifest.name, e.manifest.id, subtitle));
        if (e.manifest.id == keepId)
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
        if (e.manifest.id == id)
            return &e;
    }
    return nullptr;
}

void PluginMarketplaceDialog::updateDetail()
{
    const Entry *e = currentEntry();
    if (!e) {
        m_titleLabel->setText(tr("未选择扩展"));
        m_metaLabel->clear();
        m_descLabel->setText(tr("请从左侧选择扩展，或通过上方「导入与目录」安装 .vxext / 本地扩展目录。"));
        m_contributesLabel->clear();
        m_configBox->hide();
        m_sandboxLabel->clear();
        m_permsLabel->clear();
        m_installBtn->hide();
        m_openBtn->hide();
        m_toggleBtn->hide();
        m_exportBtn->hide();
        m_openDirBtn->hide();
        m_uninstallBtn->hide();
        return;
    }

    const Extension::Manifest &m = e->manifest;
    m_titleLabel->setText(QStringLiteral("%1  %2").arg(iconOfManifest(m), m.name));

    QString sourceText;
    if (e->builtIn)
        sourceText = tr("软件内置扩展");
    else if (e->installed)
        sourceText = tr("本机已安装（%1）").arg(QDir::toNativeSeparators(m.dirPath));
    else
        sourceText = tr("推荐扩展市场（未安装）");

    QString runtimeText = tr("未安装");
    if (e->hasLoadError) {
        runtimeText = tr("清单或文件校验失败");
    } else if (e->installed) {
        if (e->disabled) {
            runtimeText = tr("已停用");
        } else if (m_context.host) {
            const auto st = m_context.host->status(m.id);
            switch (st.state) {
            case Extension::Host::State::Inactive:
                runtimeText = tr("已就绪（按需激活）");
                break;
            case Extension::Host::State::Active:
                runtimeText = tr("运行中");
                break;
            case Extension::Host::State::Failed:
                runtimeText = tr("已异常停用：%1").arg(st.lastError);
                break;
            }
        } else {
            runtimeText = tr("已启用");
        }
    }

    m_metaLabel->setText(tr("ID：%1  |  版本：%2  |  发布者：%3  |  分类：%4\n来源：%5  |  状态：%6")
                             .arg(m.id,
                                  m.version,
                                  m.publisher.isEmpty() ? QStringLiteral("-") : m.publisher,
                                  e->category,
                                  sourceText,
                                  runtimeText));

    if (e->hasLoadError)
        m_descLabel->setText(tr("加载错误：\n%1").arg(e->loadErrorText));
    else
        m_descLabel->setText(m.description.isEmpty() ? tr("暂无简介") : m.description);

    m_contributesLabel->setText(formatContributes(m.contributes));
    rebuildConfigForm(e);

    const bool hasSidebar = !m.contributes.sidebarViews.isEmpty();
    const bool hasHw = m.permissions.contains(QStringLiteral("channels:read"))
                       || m.permissions.contains(QStringLiteral("device:send"))
                       || m.permissions.contains(QStringLiteral("automation"));
    QStringList sandboxNotes;
    sandboxNotes.append(QStringLiteral("• %1").arg(
        m.main.isEmpty()
            ? tr("无后台 JS 宿主脚本（按需通过能力宿主执行）")
            : tr("独立 QJSEngine 沙盒运行，带 2000ms 看门狗与按需激活")));
    if (hasSidebar) {
        const bool persist = m.permissions.contains(QStringLiteral("session:persist"));
        sandboxNotes.append(QStringLiteral("• %1").arg(
            persist ? tr("侧边栏 WebView 使用按扩展 ID 隔离的持久化数据仓（不混用 Cookie）")
                    : tr("侧边栏 WebView 使用临时无痕数据仓（关闭即清）")));
    }
    sandboxNotes.append(QStringLiteral("• %1").arg(
        hasHw ? tr("已申请上位机数据或设备控制权限（将在加载/安装前向用户确认）")
              : tr("零设备控制权限（无法访问串口收发或自动化流程）")));
    m_sandboxLabel->setText(sandboxNotes.join(QLatin1Char('\n')));

    QStringList permLines;
    for (const QString &perm : m.permissions) {
        const QString prefix = Extension::isDangerousPermission(perm) ? tr("⚠ [高权限] ") : QStringLiteral("✓ ");
        permLines.append(prefix + Extension::permissionLabel(perm));
    }
    if (permLines.isEmpty())
        permLines.append(tr("✓ 无敏感权限申请"));
    m_permsLabel->setText(permLines.join(QLatin1Char('\n')));

    m_installBtn->setVisible(!e->installed);
    m_openBtn->setVisible(e->installed && !e->disabled && !e->hasLoadError && hasSidebar);
    m_toggleBtn->setVisible(e->installed && !e->hasLoadError);
    m_toggleBtn->setText(e->disabled ? tr("启用") : tr("停用"));
    m_exportBtn->setVisible(e->installed && !e->hasLoadError);
    m_openDirBtn->setVisible(e->installed && !e->builtIn && !m.dirPath.isEmpty());
    m_uninstallBtn->setVisible(e->installed && !e->builtIn);
}

void PluginMarketplaceDialog::rebuildConfigForm(const Entry *e)
{
    if (!m_configBox || !m_configForm)
        return;
    while (m_configForm->rowCount() > 0)
        m_configForm->removeRow(0);

    if (!e || !e->installed || e->hasLoadError || e->manifest.contributes.configuration.isEmpty()) {
        m_configBox->hide();
        return;
    }

    const Extension::Manifest &m = e->manifest;
    const QString extId = m.id;
    const bool editable = m_context.host && m_context.host->find(extId) && !e->disabled;

    for (const Extension::Setting &s : m.contributes.configuration) {
        const QString title = s.title.isEmpty() ? s.key : s.title;
        const QJsonValue current = editable
                                       ? m_context.host->configuration(extId, s.key)
                                       : (s.defaultValue.isUndefined() ? QJsonValue() : s.defaultValue);
        const QString key = s.key;
        auto applyVal = [this, extId, key](const QJsonValue &val) {
            if (!m_context.host)
                return;
            QString err;
            if (!m_context.host->updateConfiguration(extId, key, val, &err))
                m_statusLabel->setText(err);
            else
                m_statusLabel->setText(tr("已更新配置项：%1").arg(key));
        };

        if (s.type == QLatin1String("boolean")) {
            auto *cb = new QCheckBox(m_configBox);
            cb->setChecked(current.toBool(false));
            cb->setEnabled(editable);
            if (!s.description.isEmpty())
                cb->setToolTip(s.description);
            connect(cb, &QCheckBox::toggled, this, [applyVal](bool checked) { applyVal(checked); });
            m_configForm->addRow(title + QLatin1Char(':'), cb);
        } else if (s.type == QLatin1String("number")) {
            auto *spin = new QDoubleSpinBox(m_configBox);
            spin->setRange(-1e9, 1e9);
            spin->setDecimals(4);
            spin->setValue(current.toDouble(0.0));
            spin->setEnabled(editable);
            if (!s.description.isEmpty())
                spin->setToolTip(s.description);
            connect(spin, &QDoubleSpinBox::valueChanged, this, [applyVal](double v) { applyVal(v); });
            m_configForm->addRow(title + QLatin1Char(':'), spin);
        } else if (s.type == QLatin1String("enum")) {
            auto *combo = new QComboBox(m_configBox);
            combo->addItems(s.enumValues);
            const int idx = s.enumValues.indexOf(current.toString());
            if (idx >= 0)
                combo->setCurrentIndex(idx);
            combo->setEnabled(editable);
            if (!s.description.isEmpty())
                combo->setToolTip(s.description);
            connect(combo, &QComboBox::currentTextChanged, this, [applyVal](const QString &t) { applyVal(t); });
            m_configForm->addRow(title + QLatin1Char(':'), combo);
        } else {
            auto *edit = new QLineEdit(current.toString(), m_configBox);
            edit->setEnabled(editable);
            if (!s.description.isEmpty())
                edit->setToolTip(s.description);
            connect(edit, &QLineEdit::editingFinished, this, [edit, applyVal] { applyVal(edit->text()); });
            m_configForm->addRow(title + QLatin1Char(':'), edit);
        }
    }
    m_configBox->show();
}

bool PluginMarketplaceDialog::confirmPermissions(const Extension::Manifest &manifest)
{
    bool hasRisk = false;
    QStringList lines;
    for (const QString &perm : manifest.permissions) {
        if (Extension::isDangerousPermission(perm))
            hasRisk = true;
        lines.append(QStringLiteral("• %1").arg(Extension::permissionLabel(perm)));
    }
    if (!hasRisk)
        return true;

    const QString msg = tr("确定安装扩展「%1」（%2）吗？\n\n该扩展申请以下高权限：\n%3")
                            .arg(manifest.name, manifest.id, lines.join(QLatin1Char('\n')));
    QMessageBox box(QMessageBox::Question, tr("确认安装扩展"), msg, QMessageBox::NoButton, this);
    QPushButton *yesBtn = box.addButton(tr("允许并安装"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.exec();
    return box.clickedButton() == yesBtn;
}

void PluginMarketplaceDialog::installSelected()
{
    const Entry *e = currentEntry();
    if (!e || e->installed)
        return;

    Extension::Manifest toInstall = e->manifest;
    QMap<QString, QByteArray> toFiles = e->files;
    const QString downloadUrl = e->downloadUrl;
    const QString sha256 = e->sha256;

    if (!confirmPermissions(toInstall))
        return;

    QString error;
    if (!downloadUrl.isEmpty()) {
        m_statusLabel->setText(tr("正在下载 %1…").arg(toInstall.name));
        QJsonObject pkg;
        if (!downloadPackageJson(QUrl(downloadUrl), sha256, &pkg, &error)
            || !Extension::parsePackageJson(pkg, &toInstall, &toFiles, &error)) {
            m_statusLabel->clear();
            QMessageBox::warning(this, tr("安装失败"), error);
            return;
        }
    }

    if (!Extension::installPackage(extensionsDir(), toInstall, toFiles, &error)) {
        m_statusLabel->clear();
        QMessageBox::warning(this, tr("安装失败"), error);
        return;
    }

    Extension::setDisabled(toInstall.id, false);
    reloadHostAndList(toInstall.id);
    m_statusLabel->setText(tr("已安装并加载扩展「%1」").arg(toInstall.name));
}

void PluginMarketplaceDialog::toggleEnabledSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || e->hasLoadError)
        return;
    const QString id = e->manifest.id;
    const QString name = e->manifest.name;
    const bool nextDisabled = !e->disabled;
    Extension::setDisabled(id, nextDisabled);
    reloadHostAndList(id);
    m_statusLabel->setText(nextDisabled ? tr("已停用「%1」").arg(name) : tr("已启用「%1」").arg(name));
}

void PluginMarketplaceDialog::openInSidebarSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || e->manifest.contributes.sidebarViews.isEmpty())
        return;
    const QString viewId = e->manifest.contributes.sidebarViews.first().id;
    emit openPluginInSidebarRequested(viewId);
}

void PluginMarketplaceDialog::exportSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || e->hasLoadError)
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出扩展包"), e->manifest.id + QStringLiteral(".vxext"), tr("Velix 扩展包 (*.vxext)"));
    if (path.isEmpty())
        return;
    QString error;
    if (!Extension::exportPackage(e->manifest, path, &error)) {
        QMessageBox::warning(this, tr("导出失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已导出 .vxext 到：%1").arg(QDir::toNativeSeparators(path)));
}

void PluginMarketplaceDialog::openFolderSelected()
{
    const Entry *e = currentEntry();
    if (!e || e->builtIn || e->manifest.dirPath.isEmpty())
        return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(e->manifest.dirPath));
}

void PluginMarketplaceDialog::uninstallSelected()
{
    const Entry *e = currentEntry();
    if (!e || !e->installed || e->builtIn)
        return;
    const QString id = e->manifest.id;
    const QString name = e->manifest.name;
    if (QMessageBox::question(this, tr("卸载扩展"),
                              tr("确定卸载扩展「%1」(%2)吗？其扩展目录将被移除。").arg(name, id))
        != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (e->hasLoadError && !e->manifest.dirPath.isEmpty()) {
        QDir dir(e->manifest.dirPath);
        if (dir.exists() && !dir.removeRecursively())
            error = tr("删除目录失败：%1").arg(e->manifest.dirPath);
    } else {
        Extension::uninstall(extensionsDir(), id, &error);
    }
    if (!error.isEmpty()) {
        QMessageBox::warning(this, tr("卸载失败"), error);
        return;
    }
    reloadHostAndList();
    m_statusLabel->setText(tr("已卸载扩展「%1」").arg(name));
}

void PluginMarketplaceDialog::importPackageFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("安装 .vxext 扩展包"), QString(), tr("Velix 扩展包 (*.vxext);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    Extension::Manifest parsed;
    QMap<QString, QByteArray> files;
    QString error;
    if (!Extension::parsePackage(path, &parsed, &files, &error)) {
        QMessageBox::warning(this, tr("导入失败"), error);
        return;
    }
    if (!confirmPermissions(parsed))
        return;
    if (!Extension::installPackage(extensionsDir(), parsed, files, &error)) {
        QMessageBox::warning(this, tr("安装失败"), error);
        return;
    }
    Extension::setDisabled(parsed.id, false);
    reloadHostAndList(parsed.id);
    m_statusLabel->setText(tr("已导入并安装扩展：%1").arg(parsed.name));
}

void PluginMarketplaceDialog::installFromLocalFolder()
{
    const QString srcDir = QFileDialog::getExistingDirectory(this, tr("选择包含 manifest.json 的扩展目录"));
    if (srcDir.isEmpty())
        return;
    Extension::Manifest preview;
    QStringList errs;
    if (!Extension::Manifest::load(srcDir, &preview, &errs)) {
        QMessageBox::warning(this, tr("扩展目录无效"), errs.join(QLatin1Char('\n')));
        return;
    }
    if (!confirmPermissions(preview))
        return;
    QString installedId;
    QString error;
    if (!Extension::installFromFolder(extensionsDir(), srcDir, &installedId, &error)) {
        QMessageBox::warning(this, tr("安装失败"), error);
        return;
    }
    Extension::setDisabled(installedId, false);
    reloadHostAndList(installedId);
    m_statusLabel->setText(tr("已从目录安装扩展：%1").arg(preview.name));
}

void PluginMarketplaceDialog::createStarterExtensionProject()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("新建多文件扩展项目"));
    auto *idEdit = new QLineEdit(&dlg);
    idEdit->setPlaceholderText(tr("例如: local.uart-helper（发布者.名称）"));
    idEdit->setText(QStringLiteral("local.my-extension"));
    auto *nameEdit = new QLineEdit(&dlg);
    nameEdit->setPlaceholderText(tr("例如: 我的串口助手扩展"));
    nameEdit->setText(tr("我的自定义扩展"));

    auto *form = new QFormLayout(&dlg);
    form->addRow(tr("扩展 ID:"), idEdit);
    form->addRow(tr("扩展名称:"), nameEdit);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString id = idEdit->text().trimmed().toLower();
    if (!id.contains(QLatin1Char('.')))
        id.prepend(QStringLiteral("local."));
    const QString name = nameEdit->text().trimmed();
    const QString targetDir = QDir(extensionsDir()).filePath(id);
    QString error;
    if (!Extension::createStarterExtension(targetDir, id, name, &error)) {
        QMessageBox::warning(this, tr("创建失败"), error);
        return;
    }

    Extension::setDisabled(id, false);
    reloadHostAndList(id);
    m_statusLabel->setText(tr("已创建多文件扩展项目（含 velix-host.d.ts）：%1").arg(targetDir));
    if (QMessageBox::question(
            this, tr("创建成功"),
            tr("已创建扩展项目「%1」，含 manifest.json、extension.js、helper.js 与 velix-host.d.ts（修改保存即自动热重载）。\n\n是否立即在文件管理器中打开该目录？")
                .arg(name))
        == QMessageBox::Yes) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(targetDir));
    }
}

void PluginMarketplaceDialog::generateHostTypeDefinitions()
{
    QString targetDir;
    if (const Entry *cur = currentEntry(); cur && cur->installed && !cur->builtIn && !cur->manifest.dirPath.isEmpty())
        targetDir = cur->manifest.dirPath;
    else
        targetDir = extensionsDir();

    QString error;
    if (!Extension::ensureHostTypeDefinitionsInDir(targetDir, &error)) {
        QMessageBox::warning(this, tr("生成失败"), error);
        return;
    }
    m_statusLabel->setText(tr("已生成/刷新 velix-host.d.ts：%1").arg(QDir::toNativeSeparators(targetDir)));
}

void PluginMarketplaceDialog::createWebExtension()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("新建侧边栏网页扩展"));
    auto *idEdit = new QLineEdit(&dlg);
    idEdit->setPlaceholderText(tr("例如: feishu-docs 或 acme.feishu（未带发布者将自动加 local.）"));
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
    form->addRow(tr("扩展 ID:"), idEdit);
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

    QString rawId = idEdit->text().trimmed().toLower();
    if (!rawId.contains(QLatin1Char('.')))
        rawId.prepend(QStringLiteral("local."));
    const QString publisher = rawId.section(QLatin1Char('.'), 0, 0);
    const QString urlText = QUrl::fromUserInput(urlEdit->text().trimmed()).toString();
    const QString displayName = nameEdit->text().trimmed();

    Extension::Manifest m;
    m.id = rawId;
    m.publisher = publisher;
    m.name = displayName;
    m.version = QStringLiteral("1.0.0");
    m.description = tr("独立沙盒侧边栏网页扩展：%1").arg(urlText);
    m.permissions = {QStringLiteral("network")};
    if (persistBox->isChecked())
        m.permissions.append(QStringLiteral("session:persist"));

    Extension::SidebarView view;
    view.id = m.id;
    view.title = displayName.left(4);
    view.icon = glyphEdit->text().trimmed().isEmpty() ? QStringLiteral("🌐") : glyphEdit->text().trimmed();
    view.url = urlText;
    view.userAgent = uaCombo->currentData().toString();
    view.allowedDomains = {QStringLiteral("*")};
    m.contributes.sidebarViews.append(view);
    m.activationEvents.append(QStringLiteral("onView:") + view.id);

    QString error;
    if (!Extension::installPackage(extensionsDir(), m, {}, &error)) {
        QMessageBox::warning(this, tr("创建失败"), error);
        return;
    }
    Extension::setDisabled(m.id, false);
    reloadHostAndList(m.id);
    m_statusLabel->setText(tr("已创建并安装网页扩展：%1").arg(m.name));
}

void PluginMarketplaceDialog::refreshRemoteCatalog()
{
    if (!m_store)
        return;
    const QString url = m_registryEdit->text().trimmed();
    if (url.isEmpty()) {
        QMessageBox::information(this, tr("未填写远程源"),
                                 tr("请先在下方「扩展源」输入远程 registry.json 地址，或直接安装内置推荐、导入本地 .vxext / 扩展目录。"));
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
    m_remoteCatalog.clear();
    for (const AppPlugin &p : remote) {
        Extension::CatalogItem item;
        Extension::Manifest m = Extension::Manifest::fromAppPlugin(p);
        m.legacySource.clear();
        m.dirPath.clear();
        if (!p.isWebApp() && !m.contributes.sidebarViews.isEmpty()) {
            const QString entry = p.entry.isEmpty() ? QStringLiteral("index.html") : p.entry;
            m.contributes.sidebarViews[0].entry = entry;
            m.contributes.sidebarViews[0].html.clear();
            if (!p.html.isEmpty())
                item.files.insert(entry, p.html.toUtf8());
        }
        item.manifest = m;
        item.category = p.category;
        item.downloadUrl = p.downloadUrl;
        item.sha256 = p.sha256;
        m_remoteCatalog.append(item);
    }
    rebuildCatalog();
    refreshList();
    m_statusLabel->setText(tr("已加载 %1 个在线源扩展").arg(m_remoteCatalog.size()));
}

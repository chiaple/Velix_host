#include "ui/remotebrowserdialog.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "comm/oauth.h"
#include "comm/remotefs.h"
#include "data/filestore.h"
#include "data/remotefoldersync.h"
#include "ui/theme.h"

namespace {

struct KindInfo
{
    const char *kind;
    const char *group;  // 分组标题
};

// 跟 iOS「文件」的「添加连接」同样的三组
const KindInfo kKinds[] = {
    {"dropbox", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "云存储")},
    {"googledrive", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "云存储")},
    {"box", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "云存储")},
    {"onedrive", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "云存储")},
    {"webdav", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "网络连接")},
    {"ftp", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "网络连接")},
    {"sftp", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "网络连接")},
    {"smb", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "网络连接")},
    {"sharepoint", QT_TRANSLATE_NOOP("RemoteConnectionDialog", "其他")},
};

constexpr int kRoleId = Qt::UserRole;
constexpr int kRolePath = Qt::UserRole + 1;
constexpr int kRoleDir = Qt::UserRole + 2;
constexpr int kRoleSize = Qt::UserRole + 3;
constexpr int kRoleModified = Qt::UserRole + 4;

// 地址补上协议、检查协议对不对。不对返回空，error 里写原因
QString normalizedUrl(const QString &kind, const QString &text, QString *error)
{
    QString url = text.trimmed();
    if (OAuthProvider::isOAuthKind(kind) && kind != QLatin1String("sharepoint"))
        return QStringLiteral("-");  // 不用地址；返回非空表示没问题
    if (kind == QLatin1String("sharepoint")) {
        if (!url.contains(QLatin1String("://")))
            url.prepend(QStringLiteral("https://"));
        if (QUrl(url).host().isEmpty()) {
            *error = RemoteConnectionDialog::tr("请填写 SharePoint 站点地址，例如 https://contoso.sharepoint.com/sites/team");
            return {};
        }
        return url;
    }
    if (kind == QLatin1String("smb") && (url.startsWith(QLatin1String("\\\\")) || url.startsWith(QLatin1String("//")))) {
        url.replace(QLatin1Char('\\'), QLatin1Char('/'));
        url = QStringLiteral("smb:") + url;  // \\服务器\共享 → smb://服务器/共享
    }
    const QString scheme = kind == QLatin1String("webdav") ? QStringLiteral("https") : kind;
    if (!url.isEmpty() && !url.contains(QLatin1String("://")))
        url.prepend(scheme + QStringLiteral("://"));
    const QUrl parsed(url);
    const QStringList allowed = kind == QLatin1String("webdav") ? QStringList{"http", "https"} : QStringList{kind};
    if (!parsed.isValid() || parsed.host().isEmpty() || !allowed.contains(parsed.scheme())
        || (kind == QLatin1String("smb") && parsed.path(QUrl::FullyDecoded).split(QLatin1Char('/'), Qt::SkipEmptyParts).isEmpty())) {
        *error = kind == QLatin1String("webdav")
                     ? RemoteConnectionDialog::tr("服务器地址应以 http:// 或 https:// 开头")
                 : kind == QLatin1String("smb")
                     ? RemoteConnectionDialog::tr("服务器地址格式应为 smb://服务器/共享[/路径]")
                     : RemoteConnectionDialog::tr("服务器地址格式应为 %1://主机[:端口][/路径]").arg(kind);
        return {};
    }
    return url;
}

}  // namespace

// ───────────────────────── 添加 / 编辑连接 ─────────────────────────

QString RemoteConnectionDialog::kindLabel(const QString &kind)
{
    if (kind == QLatin1String("dropbox"))
        return QStringLiteral("Dropbox");
    if (kind == QLatin1String("googledrive"))
        return tr("Google 云端硬盘");
    if (kind == QLatin1String("box"))
        return QStringLiteral("Box");
    if (kind == QLatin1String("onedrive"))
        return QStringLiteral("OneDrive");
    if (kind == QLatin1String("webdav"))
        return tr("WebDAV 服务器");
    if (kind == QLatin1String("ftp"))
        return tr("FTP 服务器");
    if (kind == QLatin1String("sftp"))
        return tr("SFTP 服务器");
    if (kind == QLatin1String("smb"))
        return tr("Windows 共享(SMB)");
    if (kind == QLatin1String("sharepoint"))
        return QStringLiteral("SharePoint");
    return kind;
}

RemoteConnectionDialog::RemoteConnectionDialog(RemoteConnectionStore *store, const RemoteConnection &connection,
                                               QWidget *parent)
    : QDialog(parent)
    , m_store(store)
    , m_connection(connection)
    , m_pages(new QStackedWidget(this))
    , m_name(new QLineEdit(this))
    , m_url(new QLineEdit(this))
    , m_user(new QLineEdit(this))
    , m_password(new QLineEdit(this))
    , m_clientId(new QLineEdit(this))
    , m_clientSecret(new QLineEdit(this))
    , m_login(new QPushButton(tr("登录…"), this))
    , m_kindTitle(new QLabel(this))
    , m_kindHint(new QLabel(this))
    , m_result(new QLabel(this))
    , m_test(new QPushButton(tr("测试连接"), this))
    , m_back(new QPushButton(tr("上一步"), this))
{
    setWindowTitle(connection.id.isEmpty() ? tr("添加连接") : tr("编辑连接"));
    setMinimumWidth(440);

    // 第一页：选种类
    auto *kindPage = new QWidget(m_pages);
    auto *kindLayout = new QVBoxLayout(kindPage);
    kindLayout->setContentsMargins(0, 0, 0, 0);
    kindLayout->setSpacing(4);
    QString lastGroup;
    for (const KindInfo &info : kKinds) {
        const QString kind = QString::fromLatin1(info.kind);
        const QString group = tr(info.group);
        if (group != lastGroup) {
            auto *title = new QLabel(tr("添加%1").arg(group), kindPage);
            title->setProperty("role", "sectionTitle");
            if (!lastGroup.isEmpty())
                kindLayout->addSpacing(8);
            kindLayout->addWidget(title);
            lastGroup = group;
        }
        const bool supported = RemoteConnection::supportedKinds().contains(kind);
        auto *button = new QPushButton(supported ? kindLabel(kind) : tr("%1(暂不支持)").arg(kindLabel(kind)), kindPage);
        button->setObjectName(QStringLiteral("remoteKind_") + kind);
        button->setProperty("role", "remoteKind");
        button->setEnabled(supported);
        if (!supported)
            button->setToolTip(tr("将在后续版本中支持"));
        connect(button, &QPushButton::clicked, this, [this, kind] { showForm(kind); });
        kindLayout->addWidget(button);
    }
    kindLayout->addStretch();
    auto *kindButtons = new QDialogButtonBox(QDialogButtonBox::Cancel, kindPage);
    kindButtons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(kindButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    kindLayout->addWidget(kindButtons);
    m_pages->addWidget(kindPage);

    // 第二页：表单
    auto *formPage = new QWidget(m_pages);
    m_kindTitle->setProperty("role", "sectionTitle");
    m_kindHint->setProperty("role", "hint");
    m_kindHint->setWordWrap(true);
    m_name->setObjectName(QStringLiteral("remoteName"));
    m_url->setObjectName(QStringLiteral("remoteUrl"));
    m_user->setObjectName(QStringLiteral("remoteUser"));
    m_password->setObjectName(QStringLiteral("remotePassword"));
    m_url->setInputMethodHints(Qt::ImhUrlCharactersOnly);
    m_user->setInputMethodHints(Qt::ImhNoAutoUppercase);
    m_password->setEchoMode(QLineEdit::Password);
    if (!connection.id.isEmpty())
        m_password->setPlaceholderText(tr("留空表示不修改"));
    m_clientId->setObjectName(QStringLiteral("remoteClientId"));
    m_clientSecret->setObjectName(QStringLiteral("remoteClientSecret"));
    m_clientSecret->setEchoMode(QLineEdit::Password);
    m_login->setObjectName(QStringLiteral("remoteLogin"));
    m_login->setToolTip(tr("在浏览器中登录并授权 Velix 访问"));
    connect(m_login, &QPushButton::clicked, this, &RemoteConnectionDialog::login);
    m_name->setText(connection.name);
    m_url->setText(connection.url);
    m_user->setText(connection.user);
    m_clientId->setText(connection.clientId);
    if (OAuthProvider::isOAuthKind(connection.kind) && !connection.id.isEmpty())
        m_clientSecret->setText(OAuthCredentials::fromString(store->password(connection.id)).clientSecret);
    m_result->setWordWrap(true);
    m_result->hide();

    auto *form = m_form = new QFormLayout;
    form->addRow(tr("名称"), m_name);
    form->addRow(tr("服务器地址"), m_url);
    form->addRow(tr("用户名"), m_user);
    form->addRow(tr("密码"), m_password);
    form->addRow(tr("应用 ID"), m_clientId);
    form->addRow(tr("应用密钥"), m_clientSecret);
    form->addRow(QString(), m_login);

    auto *buttons = new QDialogButtonBox(formPage);
    auto *saveButton = buttons->addButton(tr("保存"), QDialogButtonBox::AcceptRole);
    saveButton->setProperty("role", "primary");
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &RemoteConnectionDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_test, &QPushButton::clicked, this, &RemoteConnectionDialog::testConnection);
    connect(m_back, &QPushButton::clicked, this, [this] { m_pages->setCurrentIndex(0); });
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(m_back);
    bottom->addWidget(m_test);
    bottom->addStretch();
    bottom->addWidget(buttons);

    auto *formLayout = new QVBoxLayout(formPage);
    formLayout->setContentsMargins(0, 0, 0, 0);
    formLayout->addWidget(m_kindTitle);
    formLayout->addWidget(m_kindHint);
    formLayout->addLayout(form);
    formLayout->addWidget(m_result);
    formLayout->addStretch();
    formLayout->addLayout(bottom);
    m_pages->addWidget(formPage);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_pages);

    if (connection.id.isEmpty()) {
        m_pages->setCurrentIndex(0);
    } else {
        showForm(connection.kind);
        m_back->hide();  // 编辑时不换种类
    }
}

void RemoteConnectionDialog::showForm(const QString &kind)
{
    m_connection.kind = kind;
    m_kindTitle->setText(kindLabel(kind));
    if (kind == QLatin1String("webdav")) {
        m_url->setPlaceholderText(QStringLiteral("https://dav.jianguoyun.com/dav/"));
        m_kindHint->setText(tr("坚果云、Nextcloud、群晖 NAS 等支持 WebDAV；百度网盘、阿里云盘等可通过 Alist 转为 WebDAV。"
                               "坚果云的密码应填写「第三方应用密码」。"));
    } else if (kind == QLatin1String("sftp")) {
        m_url->setPlaceholderText(QStringLiteral("sftp://192.168.1.10/home/pi"));
        m_kindHint->setText(tr("通过 SSH 访问 Linux 开发板、树莓派、服务器或 NAS 上的文件。端口默认 22，可在地址后附加起始路径。"
                               "优先使用 ssh-agent 和 ~/.ssh 中的私钥登录，失败时使用密码。"));
    } else if (kind == QLatin1String("smb")) {
        m_url->setPlaceholderText(QStringLiteral("smb://192.168.1.10/共享"));
        m_kindHint->setText(tr("Windows 共享文件夹、NAS 等。也可填写 \\\\服务器\\共享。"
                               "通过系统挂载访问：macOS 挂载到「/Volumes」，Windows 使用系统登录的共享。用户名留空表示以访客身份访问。"));
    } else if (kind == QLatin1String("ftp")) {
        m_url->setPlaceholderText(QStringLiteral("ftp://192.168.1.10/"));
        m_kindHint->setText(tr("端口默认 21；用户名留空表示匿名登录。FTP 以明文传输密码，建议仅在局域网中使用。"));
    } else if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        m_url->setPlaceholderText(QStringLiteral("https://contoso.sharepoint.com/sites/team"));
        m_kindHint->setText(kind == QLatin1String("sharepoint")
            ? tr("需要先在 Azure 门户「应用注册」中注册应用：平台选「移动和桌面应用程序」，重定向 URI 填写 %1，"
                 "API 权限添加 Files.ReadWrite.All 和 Sites.ReadWrite.All。无需应用密钥。站点地址填写 SharePoint 站点的网址。")
                  .arg(OAuthLogin::redirectUri())
            : tr("需要先在 Azure 门户「应用注册」中注册应用：平台选「移动和桌面应用程序」，重定向 URI 填写 %1，"
                 "API 权限添加 Files.ReadWrite.All。无需应用密钥。").arg(OAuthLogin::redirectUri()));
    } else if (kind == QLatin1String("googledrive")) {
        m_kindHint->setText(tr("需要先在 Google Cloud 控制台启用 Google Drive API，并创建类型为「桌面应用」的 OAuth 客户端 ID，"
                               "将客户端 ID 和客户端密钥填入下方。"));
    } else if (kind == QLatin1String("dropbox")) {
        m_kindHint->setText(tr("需要先在 Dropbox App Console 创建应用(Scoped access)，权限勾选 files.metadata.read、"
                               "files.content.read 和 files.content.write，Redirect URI 填写 %1。无需应用密钥。")
                                .arg(OAuthLogin::redirectUri()));
    } else if (kind == QLatin1String("box")) {
        m_kindHint->setText(tr("需要先在 Box 开发者控制台创建 Custom App(用户身份验证 OAuth 2.0)，Redirect URI 填写 %1，"
                               "将 Client ID 和 Client Secret 填入下方。").arg(OAuthLogin::redirectUri()));
    } else {
        m_url->setPlaceholderText(QString());
        m_kindHint->clear();
    }
    m_kindHint->setVisible(!m_kindHint->text().isEmpty());
    // 云存储：不填地址和账号(SharePoint 要站点地址)，填应用 ID、密钥，然后在浏览器里登录
    const bool cloud = OAuthProvider::isOAuthKind(kind);
    m_form->setRowVisible(m_url, !cloud || kind == QLatin1String("sharepoint"));
    if (QLabel *label = qobject_cast<QLabel *>(m_form->labelForField(m_url)))
        label->setText(kind == QLatin1String("sharepoint") ? tr("站点地址") : tr("服务器地址"));
    m_form->setRowVisible(m_user, !cloud);
    m_form->setRowVisible(m_password, !cloud);
    m_form->setRowVisible(m_clientId, cloud);
    m_form->setRowVisible(m_clientSecret, cloud);
    m_form->setRowVisible(m_login, cloud);
    m_clientSecret->setPlaceholderText(OAuthProvider::forKind(kind).secretRequired ? QString() : tr("可不填"));
    if (cloud)
        m_login->setText(m_connection.id.isEmpty() ? tr("登录…") : tr("重新登录…"));
    if (m_name->text().isEmpty())
        m_name->setPlaceholderText(kindLabel(kind));
    m_result->hide();
    m_pages->setCurrentIndex(1);
    if (cloud && kind != QLatin1String("sharepoint"))
        m_clientId->setFocus();
    else
        m_url->setFocus();
}

bool RemoteConnectionDialog::isCloud() const
{
    return OAuthProvider::isOAuthKind(m_connection.kind);
}

QString RemoteConnectionDialog::cloudSecret(QString *error) const
{
    if (!m_newCredentials.isEmpty())
        return m_newCredentials;
    if (!m_connection.id.isEmpty()) {
        OAuthCredentials stored = OAuthCredentials::fromString(m_store->password(m_connection.id));
        if (stored.hasToken() && m_connection.clientId == m_clientId->text().trimmed()
            && stored.clientSecret == m_clientSecret->text().trimmed())
            return stored.toString();
        if (stored.hasToken()) {
            *error = tr("修改应用 ID 或应用密钥后需要重新登录");
            return {};
        }
    }
    *error = tr("请先单击「登录…」，在浏览器中完成授权");
    return {};
}

void RemoteConnectionDialog::login()
{
    auto showResult = [this](const QString &text, bool ok) {
        m_result->setText(text);
        m_result->setProperty("role", ok ? "hint" : "hintError");
        Theme::repolish(m_result);
        m_result->show();
    };
    delete m_oauth;
    m_oauth = new OAuthLogin(OAuthProvider::forKind(m_connection.kind), m_clientId->text().trimmed(),
                             m_clientSecret->text().trimmed(), this);
    QUrl url;
    QString error;
    if (!m_oauth->start(&url, &error)) {
        showResult(error, false);
        return;
    }
    connect(m_oauth, &OAuthLogin::finished, this, [this, showResult](const OAuthCredentials &credentials, const QString &error) {
        m_login->setEnabled(true);
        if (error.isEmpty()) {
            m_newCredentials = credentials.toString();
            showResult(tr("已登录。单击「保存」完成添加"), true);
            raise();
            activateWindow();
        } else {
            showResult(error, false);
        }
    });
    m_login->setEnabled(false);
    showResult(tr("已在浏览器中打开登录页，请完成授权…"), true);
    QDesktopServices::openUrl(url);
    // 浏览器没打开或者用户关了页面：过一会儿可以再点
    QTimer::singleShot(5000, this, [this] { m_login->setEnabled(true); });
}

RemoteConnection RemoteConnectionDialog::formConnection() const
{
    RemoteConnection c = m_connection;
    c.url = m_url->text().trimmed();
    c.user = m_user->text().trimmed();
    c.clientId = OAuthProvider::isOAuthKind(c.kind) ? m_clientId->text().trimmed() : QString();
    c.name = m_name->text().trimmed();
    if (c.name.isEmpty()) {
        QString ignored;
        const QString host = QUrl(normalizedUrl(c.kind, c.url, &ignored)).host();
        c.name = host.isEmpty() ? kindLabel(c.kind) : host;
    }
    return c;
}

void RemoteConnectionDialog::testConnection()
{
    RemoteConnection c = formConnection();
    auto showResult = [this](const QString &text, bool ok) {
        m_result->setText(text);
        m_result->setProperty("role", ok ? "hint" : "hintError");
        Theme::repolish(m_result);
        m_result->show();
    };
    QString urlError;
    c.url = normalizedUrl(c.kind, c.url, &urlError);
    if (c.url.isEmpty()) {
        showResult(urlError, false);
        return;
    }
    if (c.url == QLatin1String("-"))
        c.url.clear();
    QString password = m_password->text();
    if (password.isEmpty() && !c.id.isEmpty())
        password = m_store->password(c.id);
    if (isCloud()) {
        QString error;
        password = cloudSecret(&error);
        if (password.isEmpty()) {
            showResult(error, false);
            return;
        }
    }
    delete m_testFs;
    m_testFs = RemoteFs::create(c, password, this);
    if (!m_testFs)
        return;
    connect(m_testFs, &RemoteFs::credentialsChanged, this, [this](const QString &secret) {
        if (!m_newCredentials.isEmpty())
            m_newCredentials = secret;
        else if (!m_connection.id.isEmpty())
            m_store->updatePassword(m_connection.id, secret);
    });
    m_test->setEnabled(false);
    showResult(tr("正在连接…"), true);
    connect(m_testFs, &RemoteFs::listed, this, [this, showResult](const QString &, const QList<RemoteItem> &items,
                                                                   const QString &error) {
        m_test->setEnabled(true);
        if (error.isEmpty())
            showResult(tr("连接成功，根目录下有 %n 项", nullptr, int(items.size())), true);
        else
            showResult(tr("连接失败：%1").arg(error), false);
        m_testFs->deleteLater();
    });
    m_testFs->list(QStringLiteral("/"));
}

void RemoteConnectionDialog::save()
{
    RemoteConnection c = formConnection();
    QString urlError;
    c.url = normalizedUrl(c.kind, c.url, &urlError);
    if (c.url.isEmpty()) {
        m_result->setText(urlError);
        m_result->setProperty("role", "hintError");
        Theme::repolish(m_result);
        m_result->show();
        m_url->setFocus();
        return;
    }
    if (c.url == QLatin1String("-"))
        c.url.clear();
    QString password = m_password->text();
    if (isCloud()) {
        password = cloudSecret(&urlError);
        if (password.isEmpty()) {
            m_result->setText(urlError);
            m_result->setProperty("role", "hintError");
            Theme::repolish(m_result);
            m_result->show();
            return;
        }
    }
    m_savedId = m_store->save(c, password, !isCloud() && !c.id.isEmpty());
    accept();
}

// ───────────────────────── 浏览在线位置 ─────────────────────────

RemoteBrowserDialog::RemoteBrowserDialog(RemoteConnectionStore *connections, FileStore *files, const QString &folder,
                                         QWidget *parent)
    : QDialog(parent)
    , m_connections(connections)
    , m_files(files)
    , m_folder(folder)
    , m_connectionList(new QListWidget(this))
    , m_editConnection(new QPushButton(tr("编辑"), this))
    , m_removeConnection(new QPushButton(tr("删除"), this))
    , m_up(new QPushButton(this))
    , m_refresh(new QPushButton(this))
    , m_path(new QLabel(this))
    , m_items(new QListWidget(this))
    , m_status(new QLabel(this))
    , m_add(new QPushButton(tr("添加到文件区"), this))
    , m_upload(new QPushButton(tr("上传文件…"), this))
    , m_addOnline(new QPushButton(tr("添加为在线文件"), this))
{
    setWindowTitle(tr("在线位置"));
    resize(880, 500);

    m_connectionList->setObjectName(QStringLiteral("remoteConnections"));
    m_connectionList->setFixedWidth(200);
    connect(m_connectionList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        openConnection(item ? item->data(kRoleId).toString() : QString());
    });
    auto *addConnectionButton = new QPushButton(tr("添加连接"), this);
    Theme::attachButtonIcon(addConnectionButton, QStringLiteral("plus"), QStringLiteral("iconText"), 12,
                            QStringLiteral("text"));
    connect(addConnectionButton, &QPushButton::clicked, this, &RemoteBrowserDialog::addConnection);
    connect(m_editConnection, &QPushButton::clicked, this, &RemoteBrowserDialog::editConnection);
    m_removeConnection->setProperty("role", "dangerButton");
    connect(m_removeConnection, &QPushButton::clicked, this, &RemoteBrowserDialog::removeConnection);
    auto *connectionButtons = new QHBoxLayout;
    connectionButtons->addWidget(m_editConnection);
    connectionButtons->addWidget(m_removeConnection);
    auto *left = new QVBoxLayout;
    left->addWidget(addConnectionButton);
    left->addWidget(m_connectionList, 1);
    left->addLayout(connectionButtons);

    Theme::setButtonIcon(m_up, QStringLiteral("arrow-up"), QStringLiteral("iconText"), 13, QStringLiteral("text"));
    m_up->setToolTip(tr("上一级"));
    connect(m_up, &QPushButton::clicked, this, [this] {
        const int slash = m_cwd.lastIndexOf(QLatin1Char('/'));
        navigate(slash <= 0 ? QStringLiteral("/") : m_cwd.left(slash));
    });
    Theme::setButtonIcon(m_refresh, QStringLiteral("reset"), QStringLiteral("iconText"), 13, QStringLiteral("text"));
    m_refresh->setToolTip(tr("刷新"));
    connect(m_refresh, &QPushButton::clicked, this, [this] { navigate(m_cwd); });
    m_path->setProperty("role", "commandName");
    m_path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *pathBar = new QHBoxLayout;
    pathBar->addWidget(m_up);
    pathBar->addWidget(m_refresh);
    pathBar->addWidget(m_path, 1);

    m_items->setObjectName(QStringLiteral("remoteItems"));
    m_items->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_items->setIconSize(QSize(16, 16));
    connect(m_items, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (item->data(kRoleDir).toBool())
            navigate(item->data(kRolePath).toString());
        else
            addSelected();
    });
    connect(m_items, &QListWidget::itemSelectionChanged, this, &RemoteBrowserDialog::updateButtons);

    m_status->setProperty("role", "commandContent");
    m_status->setWordWrap(true);
    m_add->setProperty("role", "primary");
    m_add->setToolTip(tr("下载到本机并添加到文件区；文件区中单击绿色勾可释放本机副本"));
    connect(m_add, &QPushButton::clicked, this, &RemoteBrowserDialog::addSelected);
    m_addOnline->setObjectName(QStringLiteral("remoteAddOnline"));
    m_addOnline->setToolTip(tr("不下载，直接添加到文件区；视频播放器可在线播放，发送、传输前在文件区单击云图标保存到本机"));
    connect(m_addOnline, &QPushButton::clicked, this, &RemoteBrowserDialog::addOnline);
    m_addFolder = new QPushButton(tr("添加文件夹"), this);
    m_addFolder->setObjectName(QStringLiteral("remoteAddFolder"));
    m_addFolder->setToolTip(tr("将选中的文件夹(未选中文件夹时为当前文件夹)添加到文件区，内容实时读取："
                               "展开该文件夹或其子文件夹时自动读取最新内容，在线新增、删除的文件随之更新"));
    connect(m_addFolder, &QPushButton::clicked, this, &RemoteBrowserDialog::addFolder);
    m_upload->setObjectName(QStringLiteral("remoteUpload"));
    m_upload->setToolTip(tr("把本机文件上传到当前在线文件夹"));
    connect(m_upload, &QPushButton::clicked, this, [this] {
        const QStringList files = QFileDialog::getOpenFileNames(this, tr("选择要上传的文件"));
        if (!files.isEmpty())
            uploadFiles(files);
    });
    auto *close = new QPushButton(tr("关闭"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(m_status, 1);
    bottom->addWidget(m_upload);
    bottom->addWidget(m_addFolder);
    bottom->addWidget(m_addOnline);
    bottom->addWidget(m_add);
    bottom->addWidget(close);

    auto *right = new QVBoxLayout;
    right->addLayout(pathBar);
    right->addWidget(m_items, 1);
    right->addLayout(bottom);

    auto *layout = new QHBoxLayout(this);
    layout->setSpacing(12);
    layout->addLayout(left);
    layout->addLayout(right, 1);

    reloadConnections();
    if (m_connectionList->count() == 0)
        updateButtons();
}

void RemoteBrowserDialog::reloadConnections(const QString &select)
{
    const QString current = select.isEmpty() ? m_connectionId : select;
    const QSignalBlocker blocker(m_connectionList);
    m_connectionList->clear();
    QListWidgetItem *toSelect = nullptr;
    for (const RemoteConnection &c : m_connections->connections()) {
        auto *item = new QListWidgetItem(Theme::icon(QStringLiteral("cloud"), QStringLiteral("iconText"), 16),
                                         c.name, m_connectionList);
        item->setData(kRoleId, c.id);
        item->setToolTip(QStringLiteral("%1\n%2").arg(RemoteConnectionDialog::kindLabel(c.kind), c.url));
        if (c.id == current || !toSelect)
            toSelect = item;
    }
    if (toSelect) {
        m_connectionList->setCurrentItem(toSelect);
        if (toSelect->data(kRoleId).toString() != m_connectionId || !select.isEmpty())
            openConnection(toSelect->data(kRoleId).toString());
    } else {
        openConnection(QString());
    }
}

void RemoteBrowserDialog::openConnection(const QString &id)
{
    if (m_fs)
        m_fs->deleteLater();
    m_fs = nullptr;
    m_listed = false;
    m_connectionId = id;
    m_items->clear();
    const auto connection = m_connections->find(id);
    if (!connection) {
        m_path->clear();
        m_status->setText(m_connections->connections().isEmpty()
                              ? tr("尚无在线位置。单击「＋ 添加连接」连接 WebDAV 服务器等")
                              : QString());
        updateButtons();
        return;
    }
    m_fs = RemoteFs::create(*connection, m_connections->password(id), this);
    if (!m_fs) {
        m_path->clear();
        m_status->setText(tr("暂不支持「%1」类型的连接").arg(RemoteConnectionDialog::kindLabel(connection->kind)));
        updateButtons();
        return;
    }
    connect(m_fs, &RemoteFs::credentialsChanged, this,
            [this, id](const QString &secret) { m_connections->updatePassword(id, secret); });
    connect(m_fs, &RemoteFs::listed, this, &RemoteBrowserDialog::showItems);
    navigate(QStringLiteral("/"));
}

void RemoteBrowserDialog::navigate(const QString &path)
{
    if (!m_fs)
        return;
    m_cwd = path.isEmpty() ? QStringLiteral("/") : path;
    const auto connection = m_connections->find(m_connectionId);
    m_path->setText((connection ? connection->name : QString()) + (m_cwd == QLatin1String("/") ? QString() : m_cwd));
    m_items->clear();
    m_listed = false;
    m_status->setText(tr("正在读取…"));
    updateButtons();
    m_fs->list(m_cwd);
}

void RemoteBrowserDialog::showItems(const QString &path, const QList<RemoteItem> &items, const QString &error)
{
    if (sender() != m_fs || path != m_cwd)
        return;  // 已经换了连接或文件夹
    m_items->clear();
    if (!error.isEmpty()) {
        m_status->setText(tr("读取失败：%1").arg(error));
        m_status->setProperty("role", "hintError");
        Theme::repolish(m_status);
        updateButtons();
        return;
    }
    m_listed = true;
    m_status->setProperty("role", "commandContent");
    Theme::repolish(m_status);
    const QLocale locale;
    for (const RemoteItem &entry : items) {
        auto *item = new QListWidgetItem(
            Theme::icon(entry.isDir ? QStringLiteral("files") : QStringLiteral("file"), QStringLiteral("iconText"), 16),
            entry.name, m_items);
        item->setData(kRolePath, entry.path);
        item->setData(kRoleDir, entry.isDir);
        item->setData(kRoleSize, entry.size);
        item->setData(kRoleModified, entry.modified.isValid() ? entry.modified.toMSecsSinceEpoch() : 0);
        QStringList tip{entry.path};
        if (entry.size >= 0)
            tip.append(locale.formattedDataSize(entry.size));
        if (entry.modified.isValid())
            tip.append(tr("修改时间 %1").arg(entry.modified.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
        item->setToolTip(tip.join(QLatin1Char('\n')));
    }
    m_status->setText(items.isEmpty() ? tr("此文件夹为空") : tr("双击文件夹进入，选择文件后添加到文件区"));
    updateButtons();
}

void RemoteBrowserDialog::addConnection()
{
    RemoteConnectionDialog dialog(m_connections, RemoteConnection{}, this);
    if (dialog.exec() == QDialog::Accepted)
        reloadConnections(dialog.savedId());
}

void RemoteBrowserDialog::editConnection()
{
    const auto connection = m_connections->find(m_connectionId);
    if (!connection)
        return;
    RemoteConnectionDialog dialog(m_connections, *connection, this);
    if (dialog.exec() == QDialog::Accepted)
        reloadConnections(dialog.savedId());
}

void RemoteBrowserDialog::removeConnection()
{
    const auto connection = m_connections->find(m_connectionId);
    if (!connection)
        return;
    const auto answer = QMessageBox::question(
        this, tr("删除连接"),
        tr("删除连接「%1」？\n已保存到本机的文件仍可使用，但无法再从在线位置读取或保存。").arg(connection->name));
    if (answer != QMessageBox::Yes)
        return;
    m_connectionId.clear();
    m_connections->remove(connection->id);
    reloadConnections();
}

void RemoteBrowserDialog::addSelected()
{
    if (!m_queue.isEmpty())
        return;
    for (QListWidgetItem *item : m_items->selectedItems())
        if (!item->data(kRoleDir).toBool())
            m_queue.append(RemoteRef{m_connectionId, item->data(kRolePath).toString()});
    m_queueTotal = int(m_queue.size());
    m_added = 0;
    m_failed.clear();
    if (m_queue.isEmpty())
        return;
    const auto connection = m_connections->find(m_connectionId);
    if (!connection) {
        m_queue.clear();
        return;
    }
    // 下载用单独一个，浏览时换连接、换文件夹不影响正在下载的
    RemoteFs *fs = RemoteFs::create(*connection, m_connections->password(connection->id), this);
    if (!fs) {
        m_queue.clear();
        return;
    }
    connect(fs, &RemoteFs::credentialsChanged, this,
            [this, id = connection->id](const QString &secret) { m_connections->updatePassword(id, secret); });
    connect(fs, &RemoteFs::downloadProgress, this, [this](const QString &path, qint64 received, qint64 total) {
        const QString name = path.section(QLatin1Char('/'), -1);
        const int done = m_queueTotal - int(m_queue.size());
        m_status->setText(total > 0 ? tr("正在下载 %1(%2/%3)… %4%")
                                          .arg(name).arg(done).arg(m_queueTotal).arg(received * 100 / total)
                                    : tr("正在下载 %1(%2/%3)…").arg(name).arg(done).arg(m_queueTotal));
    });
    connect(fs, &RemoteFs::downloaded, this, [this, fs](const QString &path, const QString &localFile,
                                                       const QString &error) {
        const QString connectionId = fs->property("connectionId").toString();
        if (!error.isEmpty()) {
            m_failed.append(tr("%1：%2").arg(path.section(QLatin1Char('/'), -1), error));
        } else {
            // 同一个在线文件添加过：只更新缓存，不重复添加。
            // 加到本机文件夹的是普通本机文件(不记在线来源)：在线文件只放在在线文件夹里
            const bool online = m_files->isOnlineFolder(m_folder);
            const QString remote = online ? RemoteRef{connectionId, path}.toString() : QString();
            int existing = -1;
            for (int i = 0; i < m_files->count(); ++i)
                if (online ? m_files->at(i).remote == remote
                           : m_files->at(i).remote.isEmpty() && m_files->at(i).path == localFile)
                    existing = i;
            if (existing >= 0) {
                FileEntry entry = m_files->at(existing);
                entry.path = localFile;
                entry.markSaved();
                entry.remoteGone = false;
                m_files->update(existing, entry);
            } else {
                FileEntry entry;
                entry.name = QFileInfo(localFile).completeBaseName();
                entry.path = localFile;
                entry.remote = remote;
                entry.folder = m_folder;
                entry.markSaved();
                m_files->add(entry);
            }
            ++m_added;
        }
        if (m_queue.isEmpty()) {
            m_downloader = nullptr;
            fs->deleteLater();
            if (m_failed.isEmpty()) {
                m_status->setText(tr("已添加 %n 个文件到文件区", nullptr, m_added));
                m_status->setProperty("role", "commandContent");
            } else {
                m_status->setText(tr("已添加 %1 个，%2 个失败：\n%3").arg(m_added).arg(m_failed.size())
                                      .arg(m_failed.join(QLatin1Char('\n'))));
                m_status->setProperty("role", "hintError");
            }
            Theme::repolish(m_status);
            updateButtons();
        } else {
            downloadNext();
        }
    });
    fs->setProperty("connectionId", connection->id);
    m_downloader = fs;
    updateButtons();
    downloadNext();
}

void RemoteBrowserDialog::addOnline()
{
    int added = 0;
    for (QListWidgetItem *item : m_items->selectedItems()) {
        if (item->data(kRoleDir).toBool())
            continue;
        const RemoteRef ref{m_connectionId, item->data(kRolePath).toString()};
        const QString remote = ref.toString();
        bool exists = false;
        for (int i = 0; i < m_files->count() && !exists; ++i)
            exists = m_files->at(i).remote == remote;
        if (exists)
            continue;  // 添加过：不重复
        FileEntry entry;
        entry.path = RemoteConnectionStore::cachePath(ref);  // 以后「保存到本机」下载到这里
        entry.name = QFileInfo(entry.path).completeBaseName();
        entry.remote = remote;
        entry.folder = m_folder;
        m_files->rememberStat(remote, {item->data(kRoleSize).toLongLong(), item->data(kRoleModified).toLongLong()});
        m_files->add(entry);
        ++added;
    }
    m_status->setText(tr("已添加 %n 个在线文件到文件区", nullptr, added));
    m_status->setProperty("role", "commandContent");
    Theme::repolish(m_status);
}

void RemoteBrowserDialog::addFolder()
{
    const auto connection = m_connections->find(m_connectionId);
    if (m_folderSync || !connection || !m_fs)
        return;
    // 选中的文件夹(选了几个只取第一个)；没选文件夹就是当前文件夹
    QString remotePath = m_cwd.isEmpty() ? QStringLiteral("/") : m_cwd;
    for (QListWidgetItem *item : m_items->selectedItems()) {
        if (item->data(kRoleDir).toBool()) {
            remotePath = item->data(kRolePath).toString();
            break;
        }
    }
    const RemoteRef ref{connection->id, remotePath};
    // 已经关联过这个在线文件夹：直接重新读取那个文件夹；没有就在当前文件区文件夹下建同名的(重名加序号)
    QString target;
    for (const QString &folder : m_files->folders())
        if (!folder.isEmpty() && m_files->folderRemote(folder) == ref.toString())
            target = folder;
    if (target.isEmpty()) {
        QString name = remotePath == QLatin1String("/") ? connection->name : remotePath.section(QLatin1Char('/'), -1);
        if (name.trimmed().isEmpty())
            name = tr("在线文件夹");
        QString candidate = name;
        for (int n = 2; (target = m_files->addFolder(candidate, m_folder)).isEmpty() && n < 100; ++n)
            candidate = QStringLiteral("%1 (%2)").arg(name).arg(n);
        if (target.isEmpty())
            return;
        m_files->setFolderRemote(target, ref.toString());
    }
    QString error;
    RemoteFolderSync *sync = nullptr;
    if (m_folderSyncStarter) {
        sync = m_folderSyncStarter(target);  // 文件区在后台读，出错它自己提示
        if (!sync)
            return;
    } else {
        sync = RemoteFolderSync::create(m_connections, ref, m_files, target, this, &error);
    }
    if (!sync) {
        m_status->setText(error);
        m_status->setProperty("role", "hintError");
        Theme::repolish(m_status);
        return;
    }
    m_folderSync = sync;
    const QString folderName = FileStore::folderName(target);
    connect(sync, &RemoteFolderSync::progress, this, [this](int folders, int files) {
        m_status->setText(tr("正在读取在线文件夹… 已找到 %1 个文件(%2 个文件夹)").arg(files).arg(folders)
                          + (m_folderSyncStarter ? tr("\n在后台读取，可以关闭此窗口") : QString()));
    });
    connect(sync, &RemoteFolderSync::done, this, [this, folderName](int added, const QString &error, bool truncated) {
        QString text = tr("已添加 %1 个在线文件到文件夹「%2」").arg(added).arg(folderName);
        if (truncated)
            text += tr("(文件超过 %1 个，其余未添加)").arg(RemoteFolderSync::kMaxFiles);
        if (!error.isEmpty())
            text += QLatin1Char('\n') + tr("部分文件夹读取失败：%1").arg(error);
        m_status->setText(text);
        m_status->setProperty("role", error.isEmpty() ? "commandContent" : "hintError");
        Theme::repolish(m_status);
        m_folderSync = nullptr;  // 它随后跟着 RemoteFs 释放
        updateButtons();
    });
    m_status->setText(m_folderSyncStarter ? tr("正在读取在线文件夹…\n在后台读取，可以关闭此窗口") : tr("正在读取在线文件夹…"));
    m_status->setProperty("role", "commandContent");
    Theme::repolish(m_status);
    if (!m_folderSyncStarter)
        sync->start();  // 文件区给的已经开始了
    updateButtons();
}

void RemoteBrowserDialog::downloadNext()
{
    if (!m_downloader || m_queue.isEmpty())
        return;
    const RemoteRef ref = m_queue.takeFirst();
    m_downloader->download(ref.path, RemoteConnectionStore::cachePath(ref));
}

void RemoteBrowserDialog::updateButtons()
{
    const bool hasConnection = m_connections->find(m_connectionId).has_value();
    m_editConnection->setEnabled(hasConnection);
    m_removeConnection->setEnabled(hasConnection);
    m_up->setEnabled(m_fs && m_cwd != QLatin1String("/"));
    m_refresh->setEnabled(m_fs);
    bool anyFile = false;
    for (QListWidgetItem *item : m_items->selectedItems())
        anyFile = anyFile || !item->data(kRoleDir).toBool();
    m_add->setEnabled(anyFile && !m_downloader);
    // 在线文件只放在在线文件夹里：往本机文件夹加只能下载(「添加」)，或者整个文件夹添加为在线文件夹
    const bool onlineTarget = m_files->isOnlineFolder(m_folder);
    m_addOnline->setEnabled(anyFile && onlineTarget);
    m_add->setToolTip(onlineTarget ? tr("下载到本机并添加到文件区；文件区中单击绿色勾可释放本机副本")
                                   : tr("下载到本机，作为本机文件添加到文件区"));
    m_addOnline->setToolTip(onlineTarget ? tr("不下载，直接添加到文件区；视频播放器可在线播放，发送、传输前在文件区单击云图标保存到本机")
                                         : tr("本机文件夹中只能放本机文件：请单击「添加」下载到本机，或添加整个文件夹作为在线文件夹"));
    m_addFolder->setEnabled(m_fs && !m_folderSync);
    m_upload->setEnabled(m_fs && m_listed && !m_uploader);
}

void RemoteBrowserDialog::uploadFiles(const QStringList &files)
{
    const auto connection = m_connections->find(m_connectionId);
    if (!connection || !m_fs || m_uploader || files.isEmpty())
        return;
    // 当前文件夹里已有的同名项：同名文件夹不能传，同名文件要确认覆盖
    QStringList existing;
    QStringList blocked;
    for (int i = 0; i < m_items->count(); ++i) {
        const QListWidgetItem *item = m_items->item(i);
        for (const QString &file : files) {
            if (item->text() != QFileInfo(file).fileName())
                continue;
            (item->data(kRoleDir).toBool() ? blocked : existing).append(item->text());
        }
    }
    if (!existing.isEmpty()) {
        const auto answer = QMessageBox::question(
            this, tr("覆盖文件"),
            tr("当前文件夹中已有以下文件，是否覆盖？\n%1").arg(existing.join(QLatin1Char('\n'))));
        if (answer != QMessageBox::Yes)
            return;
    }
    m_uploadQueue.clear();
    m_uploadFailed.clear();
    for (const QString &file : files) {
        const QString name = QFileInfo(file).fileName();
        if (blocked.contains(name))
            m_uploadFailed.append(tr("%1：当前文件夹中已有同名文件夹").arg(name));
        else
            m_uploadQueue.append(file);
    }
    m_uploadTotal = int(m_uploadQueue.size());
    m_uploaded = 0;
    m_uploadDir = m_cwd;
    RemoteFs *fs = m_uploadQueue.isEmpty() ? nullptr
                                           : RemoteFs::create(*connection, m_connections->password(connection->id), this);
    if (!fs) {
        finishUpload();
        return;
    }
    connect(fs, &RemoteFs::credentialsChanged, this,
            [this, id = connection->id](const QString &secret) { m_connections->updatePassword(id, secret); });
    connect(fs, &RemoteFs::uploadProgress, this, [this](const QString &path, qint64 sent, qint64 total) {
        const QString name = path.section(QLatin1Char('/'), -1);
        const int index = m_uploadTotal - int(m_uploadQueue.size());
        m_status->setText(total > 0 ? tr("正在上传 %1(%2/%3)… %4%")
                                          .arg(name).arg(index).arg(m_uploadTotal).arg(sent * 100 / total)
                                    : tr("正在上传 %1(%2/%3)…").arg(name).arg(index).arg(m_uploadTotal));
    });
    connect(fs, &RemoteFs::uploaded, this, [this](const QString &path, const QString &error) {
        if (error.isEmpty())
            ++m_uploaded;
        else
            m_uploadFailed.append(tr("%1：%2").arg(path.section(QLatin1Char('/'), -1), error));
        if (m_uploadQueue.isEmpty())
            finishUpload();
        else
            uploadNext();
    });
    fs->setProperty("connectionId", connection->id);
    m_uploader = fs;
    updateButtons();
    uploadNext();
}

void RemoteBrowserDialog::uploadNext()
{
    if (!m_uploader || m_uploadQueue.isEmpty())
        return;
    const QString file = m_uploadQueue.takeFirst();
    m_uploader->upload(file, remoteJoinPath(m_uploadDir, QFileInfo(file).fileName()));
}

void RemoteBrowserDialog::finishUpload()
{
    const QString connectionId = m_uploader ? m_uploader->property("connectionId").toString() : m_connectionId;
    if (m_uploader)
        m_uploader->deleteLater();
    m_uploader = nullptr;
    // 还在原来的文件夹：刷新，看到刚传上去的文件
    if (connectionId == m_connectionId && m_uploadDir == m_cwd && m_uploaded > 0)
        navigate(m_cwd);
    if (m_uploadFailed.isEmpty()) {
        m_status->setText(tr("已上传 %n 个文件", nullptr, m_uploaded));
        m_status->setProperty("role", "commandContent");
    } else {
        m_status->setText(tr("已上传 %1 个，%2 个失败：\n%3").arg(m_uploaded).arg(m_uploadFailed.size())
                              .arg(m_uploadFailed.join(QLatin1Char('\n'))));
        m_status->setProperty("role", "hintError");
    }
    Theme::repolish(m_status);
    updateButtons();
}

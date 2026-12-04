#include "ui/pluginpackagepanel.h"

#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "data/pluginpackage.h"
#include "velix/velixplugin.h"

PluginPackagePanel::PluginPackagePanel(const QString &root, QWidget *parent)
    : QWidget(parent)
    , m_root(root)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto *header = new QHBoxLayout;
    auto *title = new QLabel(tr("已安装的插件"), this);
    title->setProperty("role", "sectionTitle");
    auto *install = new QPushButton(tr("安装插件…"), this);
    install->setProperty("role", "primary");
    connect(install, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("安装插件"), QString(), tr("Velix 插件 (*.vxplugin)"));
        if (!path.isEmpty() && installFile(this, m_root, path))
            refresh();
    });
    header->addWidget(title, 1);
    header->addWidget(install);
    layout->addLayout(header);
    m_list = new QVBoxLayout;
    m_list->setSpacing(6);
    layout->addLayout(m_list);
    refresh();
}

bool PluginPackagePanel::installFile(QWidget *parent, const QString &root, const QString &path)
{
    PluginPackage::Package package;
    QString error;
    if (!PluginPackage::parse(path, &package, &error)) {
        QMessageBox::warning(parent, tr("无法安装插件"), error);
        return false;
    }
    const PluginPackage::Manifest &manifest = package.manifest;
    if (package.fileName.isEmpty()) {
        QMessageBox::warning(parent, tr("无法安装插件"),
                             tr("插件「%1」没有适用于本机(%2)的版本。\n安装包包含的平台：%3")
                                 .arg(manifest.name, PluginPackage::currentPlatform(),
                                      package.platforms.isEmpty() ? tr("无") : package.platforms.join(QStringLiteral("、"))));
        return false;
    }
    if (manifest.apiVersion > VELIX_PLUGIN_API_VERSION) {
        QMessageBox::warning(parent, tr("无法安装插件"),
                             tr("插件「%1」需要插件接口第 %2 版，当前版本的上位机支持到第 %3 版，请先更新上位机。")
                                 .arg(manifest.name).arg(manifest.apiVersion).arg(VELIX_PLUGIN_API_VERSION));
        return false;
    }

    QStringList details;
    details << tr("版本：%1").arg(manifest.version.isEmpty() ? tr("未注明") : manifest.version);
    details << tr("作者：%1").arg(manifest.author.isEmpty() ? tr("未注明") : manifest.author);
    if (!manifest.description.isEmpty())
        details << manifest.description;
    QStringList permissions;
    for (const QString &permission : manifest.permissions)
        permissions << QStringLiteral("· ") + PluginPackage::permissionLabel(permission);
    QString informative = details.join(QLatin1Char('\n'));
    if (!permissions.isEmpty())
        informative += tr("\n\n此插件需要：\n%1").arg(permissions.join(QLatin1Char('\n')));
    informative += tr("\n\n插件与上位机运行在同一进程中，可访问上位机的全部数据。请仅安装来源可信的插件。安装后重启软件生效。");

    const bool replacing = QDir(QDir(root).filePath(manifest.id)).exists()
                           || QDir(QDir(root).filePath(QStringLiteral(".pending/") + manifest.id)).exists();
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("安装插件"));
    box.setText(replacing ? tr("替换已安装的插件「%1」？").arg(manifest.name) : tr("安装插件「%1」？").arg(manifest.name));
    box.setInformativeText(informative);
    QPushButton *ok = box.addButton(replacing ? tr("替换") : tr("安装"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(ok);
    box.exec();
    if (box.clickedButton() != ok)
        return false;
    if (!PluginPackage::install(root, package, &error)) {
        QMessageBox::warning(parent, tr("无法安装插件"), error);
        return false;
    }
    QMessageBox::information(parent, tr("安装插件"), tr("插件「%1」已安装，重启软件后生效。").arg(manifest.name));
    return true;
}

void PluginPackagePanel::refresh()
{
    while (QLayoutItem *item = m_list->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    const QList<PluginPackage::Installed> installed = PluginPackage::installed(m_root);
    if (installed.isEmpty()) {
        auto *empty = new QLabel(tr("尚未通过安装包安装插件。"), this);
        empty->setProperty("role", "note");
        m_list->addWidget(empty);
        return;
    }
    for (const PluginPackage::Installed &entry : installed) {
        auto *card = new QFrame(this);
        card->setProperty("role", "flowStatus");
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(12, 8, 12, 8);
        QString text = entry.manifest.name;
        if (!entry.manifest.version.isEmpty())
            text += QStringLiteral("  ") + entry.manifest.version;
        if (!entry.manifest.author.isEmpty())
            text += tr("  ·  %1").arg(entry.manifest.author);
        if (entry.pendingUninstall)
            text += tr("\n已卸载，重启软件后移除");
        else if (entry.pendingInstall)
            text += tr("\n已安装，重启软件后生效");
        auto *label = new QLabel(text, card);
        label->setWordWrap(true);
        row->addWidget(label, 1);
        if (!entry.pendingUninstall) {
            auto *remove = new QPushButton(tr("卸载"), card);
            remove->setProperty("role", "dangerButton");
            const QString id = entry.manifest.id, name = entry.manifest.name;
            connect(remove, &QPushButton::clicked, this, [this, id, name] {
                if (QMessageBox::question(this, tr("卸载插件"), tr("卸载插件「%1」？重启软件后移除。").arg(name))
                    != QMessageBox::Yes)
                    return;
                PluginPackage::scheduleUninstall(m_root, id);
                refresh();
            });
            row->addWidget(remove);
        }
        m_list->addWidget(card);
    }
}

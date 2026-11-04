#include "ui/settingsdialog.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "comm/updatechecker.h"
#include "ui/appearancedialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/shortcutdialog.h"

namespace {
QWidget *page(const QString &title, const QString &description, QWidget *parent)
{
    auto *widget = new QWidget(parent);
    auto *layout = new QVBoxLayout(widget);
    auto *heading = new QLabel(QStringLiteral("<b>%1</b>").arg(title), widget);
    auto *text = new QLabel(description, widget);
    text->setWordWrap(true);
    text->setProperty("role", "hint");
    layout->addWidget(heading);
    layout->addWidget(text);
    layout->addStretch();
    return widget;
}
}

SettingsDialog::SettingsDialog(const SettingsActions &actions, QWidget *parent)
    : QDialog(parent)
    , m_actions(actions)
{
    setWindowTitle(tr("设置"));
    resize(980, 780);

    m_categories = new QListWidget(this);
    m_pages = new QStackedWidget(this);

    const QList<QPair<QString, QWidget *>> pages = {
        {tr("常规"), page(tr("常规"), tr("这里以后放启动行为、语言等常规选项。"), m_pages)},
        {tr("外观"), m_appearance = new AppearanceDialog(m_pages, true)},
        {tr("快捷键"), m_shortcuts = new ShortcutDialog(m_pages, true)},
        {tr("协议"), m_protocols = new CustomProtocolDialog(
             actions.loadProtocols ? actions.loadProtocols() : QJsonArray(), m_pages, true)},
        {tr("数据"), [this, actions] {
            auto *widget = new QWidget(m_pages);
            auto *layout = new QVBoxLayout(widget);
            auto *note = new QLabel(tr("导入规范：第一列「帧号」，可选第二列「时间 (s)」，后面每列一个通道。"
                                       "通道表头可写为「名称 (单位)」；空值留空。时间必须等间隔。"), widget);
            note->setWordWrap(true);
            layout->addWidget(note);
            auto *importButton = new QPushButton(tr("导入 CSV…"), widget);
            auto *exportButton = new QPushButton(tr("导出 CSV…"), widget);
            layout->addWidget(importButton);
            layout->addWidget(exportButton);
            layout->addStretch();
            connect(importButton, &QPushButton::clicked, this, [actions] { if (actions.importCsv) actions.importCsv(); });
            connect(exportButton, &QPushButton::clicked, this, [actions] { if (actions.exportCsv) actions.exportCsv(); });
            return widget;
        }()},
        {tr("更新"), makeUpdatePage(actions)},
        {tr("配置备份"), makeConfigPage(actions)},
        {tr("关于"), makeAboutPage()},
    };
    for (const auto &[title, widget] : pages) {
        m_categories->addItem(title);
        m_pages->addWidget(widget);
    }
    connect(m_categories, &QListWidget::currentRowChanged, m_pages, &QStackedWidget::setCurrentIndex);
    m_categories->setCurrentRow(1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel
                                             | QDialogButtonBox::Apply, this);
    auto applyAll = [this] {
        if (m_appearance)
            m_appearance->save();
        if (m_shortcuts)
            m_shortcuts->save();
        if (m_protocols) {
            QString error;
            if (!m_protocols->commit(&error)) {
                QMessageBox::warning(this, tr("自定义协议"), error);
                return false;
            }
            if (m_actions.saveProtocols
                && !m_actions.saveProtocols(m_protocols->protocols(), &error)) {
                QMessageBox::warning(this, tr("自定义协议"), error);
                return false;
            }
        }
        return true;
    };
    connect(buttons, &QDialogButtonBox::accepted, this, [this, applyAll] {
        if (applyAll())
            accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, [this] {
        if (m_appearance)
            m_appearance->restore();
        reject();
    });
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, applyAll);

    auto *content = new QHBoxLayout;
    content->addWidget(m_categories);
    content->addWidget(m_pages, 1);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(content, 1);
    layout->addWidget(buttons);
}

QWidget *SettingsDialog::makeIntroPage(const QString &title, const QString &description,
                                       const QString &buttonText,
                                       const std::function<void()> &action)
{
    auto *widget = page(title, description, m_pages);
    auto *button = new QPushButton(buttonText, widget);
    connect(button, &QPushButton::clicked, this, [action] { if (action) action(); });
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    layout->insertWidget(layout->count() - 1, button, 0, Qt::AlignLeft);
    return widget;
}

QWidget *SettingsDialog::makeUpdatePage(const SettingsActions &actions)
{
    auto *widget = page(tr("更新"), tr("检查是否有新版本。检查结果只提示并打开下载页面。"), m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    auto *check = new QPushButton(tr("立即检查更新…"), widget);
    connect(check, &QPushButton::clicked, this, [actions] {
        if (actions.checkUpdates)
            actions.checkUpdates();
    });
    auto *autoCheck = new QCheckBox(tr("启动时自动检查更新"), widget);
    autoCheck->setChecked(QSettings().value(QStringLiteral("checkUpdates"), true).toBool());
    connect(autoCheck, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("checkUpdates"), on);
    });
    layout->insertWidget(layout->count() - 1, check, 0, Qt::AlignLeft);
    layout->insertWidget(layout->count() - 1, autoCheck);
    return widget;
}

QWidget *SettingsDialog::makeConfigPage(const SettingsActions &actions)
{
    auto *widget = page(tr("配置备份"), tr("导出当前配置、从文件导入，或恢复上次导入前的备份。"), m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    auto *exportButton = new QPushButton(tr("导出配置…"), widget);
    auto *importButton = new QPushButton(tr("导入配置…"), widget);
    auto *restoreButton = new QPushButton(tr("恢复导入前配置…"), widget);
    restoreButton->setEnabled(actions.restoreImportAvailable);
    connect(exportButton, &QPushButton::clicked, this, [actions] { if (actions.exportConfig) actions.exportConfig(); });
    connect(importButton, &QPushButton::clicked, this, [actions] { if (actions.importConfig) actions.importConfig(); });
    connect(restoreButton, &QPushButton::clicked, this, [actions] { if (actions.restoreImport) actions.restoreImport(); });
    auto *row = new QHBoxLayout;
    row->addWidget(exportButton);
    row->addWidget(importButton);
    row->addWidget(restoreButton);
    row->addStretch();
    layout->insertLayout(layout->count() - 1, row);
    return widget;
}

QWidget *SettingsDialog::makeAboutPage()
{
    auto *widget = page(tr("关于"),
                        tr("Velix 上位机 v%1\n\n通用嵌入式调试上位机，支持串口、TCP、UDP、WebSocket、MQTT、SSH 和回放。")
                            .arg(QCoreApplication::applicationVersion()),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    auto *website = new QPushButton(tr("打开项目网站"), widget);
    connect(website, &QPushButton::clicked, this, [] {
        QDesktopServices::openUrl(UpdateChecker::website());
    });
    layout->insertWidget(layout->count() - 1, website, 0, Qt::AlignLeft);
    return widget;
}

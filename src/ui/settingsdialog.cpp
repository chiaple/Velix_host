#include "ui/settingsdialog.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "comm/updatechecker.h"
#include "ui/appearancedialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/shortcutdialog.h"
#include "ui/helptext.h"
#include "ui/timelinebar.h"

namespace {
// 简单的设置页：一行说明，下面放按钮这些。标题不用写：窗口右边上面的大标题就是分类名
// help：这行字是不是说明(「设置」→「常规」里关了就不显示)；「关于」里的版本号不是
QWidget *page(const QString &title, const QString &description, QWidget *parent, bool help = true)
{
    Q_UNUSED(title);
    auto *widget = new QWidget(parent);
    auto *layout = new QVBoxLayout(widget);
    layout->setContentsMargins(9, 0, 9, 9);  // 跟外观、快捷键这些页对齐(它们是对话框嵌进来的，自带 9 像素边距)
    layout->setSpacing(12);
    auto *text = new QLabel(description, widget);
    text->setWordWrap(true);
    text->setProperty("role", "hint");
    layout->addWidget(text);
    if (help)
        HelpText::attach(text);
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

    // 左边分类：固定宽度、每项高一点、选中是圆角底色(样式见 theme.qss 的 #settingsNav)
    m_categories = new QListWidget(this);
    m_categories->setObjectName(QStringLiteral("settingsNav"));
    m_categories->setFixedWidth(172);
    m_categories->setFrameShape(QFrame::NoFrame);
    m_categories->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pages = new QStackedWidget(this);
    // 右边上面一行大标题：现在是哪一页
    auto *pageTitle = new QLabel(this);
    pageTitle->setObjectName(QStringLiteral("settingsPageTitle"));

    const QList<QPair<QString, QWidget *>> pages = {
        {tr("常规"), makeGeneralPage()},
        {tr("外观"), m_appearance = new AppearanceDialog(m_pages, true)},
        {tr("快捷键"), m_shortcuts = new ShortcutDialog(m_pages, true)},
        {tr("协议"), m_protocols = new CustomProtocolDialog(
             actions.loadProtocols ? actions.loadProtocols() : QJsonArray(), m_pages, true)},
        {tr("数据"), makeIntroPage(tr("数据"), tr("把当前缓冲区里的通道数据导出为 CSV。"
                                                   "查看导入数据请使用左上角的「CSV 文件」模式。"),
                                   tr("导出 CSV…"), actions.exportCsv)},
        {tr("更新"), makeUpdatePage(actions)},
        {tr("配置备份"), makeConfigPage(actions)},
        {tr("关于"), makeAboutPage()},
    };
    for (const auto &[title, widget] : pages) {
        m_categories->addItem(title);
        m_pages->addWidget(widget);
    }
    connect(m_categories, &QListWidget::currentRowChanged, this, [this, pageTitle](int row) {
        m_pages->setCurrentIndex(row);
        if (QListWidgetItem *item = m_categories->item(row))
            pageTitle->setText(item->text());
    });
    m_categories->setCurrentRow(1);

    // 底部按钮自己排：中文，都在右边(应用 · 取消 · 确定)，不随系统把「应用」放到左下角
    auto *applyButton = new QPushButton(tr("应用"), this);
    auto *cancelButton = new QPushButton(tr("取消"), this);
    auto *okButton = new QPushButton(tr("确定"), this);
    okButton->setDefault(true);
    applyButton->setToolTip(tr("保存现在的设置，窗口不关"));
    auto applyAll = [this] {
        if (m_showHelp)
            HelpText::setShown(m_showHelp->isChecked());
        if (m_dragFollow)
            TimelineBar::setDragFollowMs(m_dragFollow->value());
        if (m_appearance)
            m_appearance->save();
        if (m_shortcuts) {
            QString error;
            if (!m_shortcuts->save(&error)) {  // 两项按键冲突：不保存，停在快捷键页
                QMessageBox::warning(this, tr("快捷键"), error);
                return false;
            }
        }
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
    connect(okButton, &QPushButton::clicked, this, [this, applyAll] {
        if (applyAll())
            accept();
    });
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::rejected, this, [this] {  // 取消、按 Esc、点红叉都一样：外观退回打开前
        if (m_appearance)
            m_appearance->restore();
    });
    connect(applyButton, &QPushButton::clicked, this, applyAll);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(applyButton);
    buttons->addWidget(cancelButton);
    buttons->addWidget(okButton);

    auto *right = new QVBoxLayout;
    right->setSpacing(12);
    right->addWidget(pageTitle);
    right->addWidget(m_pages, 1);

    auto *content = new QHBoxLayout;
    content->setSpacing(20);
    content->addWidget(m_categories);
    content->addLayout(right, 1);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);
    layout->addLayout(content, 1);
    layout->addLayout(buttons);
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

QWidget *SettingsDialog::makeGeneralPage()
{
    auto *widget = page(tr("常规"),
                        tr("界面上的说明文字(虚线框里的提示、对话框里的灰字说明、侧边栏空着时的引导)"
                           "可以在这里关掉，省出地方。报错和预览不受影响，一直显示。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    m_showHelp = new QCheckBox(tr("显示说明文字"), widget);
    m_showHelp->setChecked(HelpText::shown());
    m_showHelp->setToolTip(tr("刚开始用时建议打开；熟悉了可以关掉，需要时再回来打开"));
    layout->insertWidget(layout->count() - 1, m_showHelp);

    // 拖时间轴滑块时画面跟过去有多快：调手感用
    m_dragFollow = new QSpinBox(widget);
    m_dragFollow->setRange(0, 1000);
    m_dragFollow->setSingleStep(10);
    m_dragFollow->setSuffix(QStringLiteral(" ms"));
    m_dragFollow->setSpecialValueText(tr("不平滑"));
    m_dragFollow->setValue(qRound(TimelineBar::dragFollowMs()));
    m_dragFollow->setToolTip(tr("拖时间轴滑块时，画面跟上鼠标的平滑时间常数：大约 3 倍这么久跟上。\n"
                                "越大越柔、越落后；0 是直接跟着鼠标。点「应用」马上生效"));
    auto *followRow = new QHBoxLayout;
    followRow->addWidget(new QLabel(tr("拖时间轴的平滑"), widget));
    followRow->addWidget(m_dragFollow);
    followRow->addStretch();
    layout->insertLayout(layout->count() - 1, followRow);
    return widget;
}

QWidget *SettingsDialog::makeAboutPage()
{
    auto *widget = page(tr("关于"),
                        tr("Velix 上位机 v%1\n\n通用嵌入式调试上位机，支持串口、TCP、UDP、WebSocket、MQTT、SSH 和回放。")
                            .arg(QCoreApplication::applicationVersion()),
                        m_pages, false);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    auto *website = new QPushButton(tr("打开项目网站"), widget);
    connect(website, &QPushButton::clicked, this, [] {
        QDesktopServices::openUrl(UpdateChecker::website());
    });
    layout->insertWidget(layout->count() - 1, website, 0, Qt::AlignLeft);
    return widget;
}

#include "ui/settingsdialog.h"
#include "ui/pluginmanager.h"
#include "ui/pluginpackagepanel.h"

#include <algorithm>

#include <QComboBox>

#include <QCheckBox>
#include <QClipboard>
#include <QHeaderView>
#include <QTableWidget>
#include <QPainter>
#include "qrcodegen.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include "comm/remoteaccess.h"
#include <QDesktopServices>
#include <QFile>
#include <QUrl>
#include <QLineEdit>
#include <QFileDialog>
#include <QFrame>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QScopeGuard>
#include <QLabel>
#include <QMessageBox>
#include <QListWidget>
#include <QFormLayout>
#include <QSpinBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include "ai/aiclient.h"
#include "ai/aiconfig.h"
#include "comm/updatechecker.h"
#include "data/language.h"
#include "data/userdirectory.h"
#include "ui/appearancedialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/shortcutdialog.h"
#include "ui/helptext.h"
#include "ui/smoothing.h"
#include "ui/theme.h"
#include "ui/logsettings.h"
#include "ui/logviewerdialog.h"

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

namespace {
// 重新启动程序(换语言、开发者模式改了插件以后)：先起新的，起来了再退出
void restartApplication()
{
#if QT_CONFIG(process)
    QTimer::singleShot(0, qApp, [] {
        QStringList arguments = QCoreApplication::arguments();
        arguments.removeFirst();
        if (QProcess::startDetached(QCoreApplication::applicationFilePath(), arguments))
            QCoreApplication::quit();
    });
#endif
}
} // namespace

SettingsDialog::SettingsDialog(const SettingsActions &actions, QWidget *parent)
    : QDialog(parent)
    , m_actions(actions)
{
    setWindowTitle(tr("设置"));
    resize(980, 780);
    setMinimumSize(560, 320);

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
        {tr("数据"), makeDataPage(actions)},
        {tr("日志"), makeLogPage()},
        {tr("服务器"), makeServerPage(actions)},
        {tr("远程控制"), makeRemotePage(actions)},
        {tr("AI 助手"), makeAiPage()},
        {tr("插件"), makePluginPage(actions)},
        {tr("更新"), makeUpdatePage(actions)},
        {tr("配置备份"), makeConfigPage(actions)},
        {tr("关于"), makeAboutPage()},
    };

    for (const auto &[title, widget] : pages) {
        if (title == tr("AI 助手")) m_aiPageRow = m_categories->count();
        m_categories->addItem(title);
        if (widget == m_appearance) {
            m_pages->addWidget(widget); // 外观页自己有整页滚动区域。
        } else {
            // QStackedWidget 会取所有页面的最小尺寸，隐藏的协议页也不能撑住窗口。
            auto *scroll = new QScrollArea(m_pages);
            scroll->setWidgetResizable(true);
            scroll->setFrameShape(QFrame::NoFrame);
            scroll->setWidget(widget);
            m_pages->addWidget(scroll);
        }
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
    okButton->setProperty("role", "primary");
    okButton->setDefault(true);
    applyButton->setToolTip(tr("保存现在的设置，窗口不关"));
    auto applyAll = [this] {
        if (m_applyServer)
            m_applyServer();
        if (m_applyDeveloper)
            m_applyDeveloper();
        if (m_applyAi)
            m_applyAi();
        if (m_applyRemote)
            m_applyRemote();
        if (m_timelineSmooth)
            Smoothing::setTimeline(m_timelineSmooth->isChecked());
        if (m_axisSmooth)
            Smoothing::setAxis(m_axisSmooth->isChecked());
        if (m_waveformFps)
            Smoothing::setWaveformMaxFps(m_waveformFps->currentData().toInt());
        if (m_language) {
            const QString code = m_language->currentData().toString();
            if (code != Language::current()) {
                Language::setCurrent(code);
                // 界面是代码搭的，建好以后不会自己换字：重启才生效
                const auto answer = QMessageBox::question(
                    this, tr("语言"), tr("换语言要重启程序才生效。现在重启吗？"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
                if (answer == QMessageBox::Yes)
                    restartApplication();
            }
        }
        if (m_userDir) {
            const QString rawTarget = m_userDir->text().trimmed();
            const QString normalizedTarget = rawTarget.isEmpty()
                ? QString()
                : QDir::cleanPath(QFileInfo(rawTarget).absoluteFilePath());
            if (normalizedTarget != UserDirectory::path()) {
                QString error;
                QString warning;
                QGuiApplication::setOverrideCursor(Qt::WaitCursor);
                bool cursorRestored = false;
                auto restoreWaitCursor = [&cursorRestored] {
                    if (!cursorRestored) {
                        cursorRestored = true;
                        QGuiApplication::restoreOverrideCursor();
                    }
                };
                const auto restoreGuard = qScopeGuard(restoreWaitCursor);
                bool ok = false;
                if (m_actions.setUserDirectory) {
                    ok = m_actions.setUserDirectory(normalizedTarget, &warning, &error);
                } else if (UserDirectory::canUseDirectory(normalizedTarget, &error)) {
                    UserDirectory::setPath(normalizedTarget);
                    ok = true;
                }
                if (!ok) {
                    restoreWaitCursor();
                    QMessageBox::warning(this, tr("用户目录"), error);
                    return false;
                }
                m_userDir->setText(UserDirectory::path());
                if (m_logFolder && !m_logFolderWasCustom && m_logFolder->text().trimmed() == m_initialLogFolder) {
                    m_logFolder->setPlaceholderText(LogSettings::defaultFolder());
                    m_logFolder->setText(LogSettings::folder());
                    m_initialLogFolder = LogSettings::folder();
                }
                if (!warning.isEmpty()) {
                    restoreWaitCursor();
                    QMessageBox::warning(this, tr("用户目录"), warning);
                }
            }
        }
        if (m_logFolder) {
            LogSettings::setFolder(m_logFolder->text().trimmed().isEmpty() ? LogSettings::defaultFolder()
                                                                           : m_logFolder->text().trimmed());
            m_logFolderWasCustom = LogSettings::isCustomFolder();
            m_initialLogFolder = LogSettings::folder();
            LogSettings::setSaveTraffic(m_saveTraffic->isChecked());
            LogSettings::setSaveFlowReports(m_saveReports->isChecked());
        }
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
    m_applyAll = applyAll;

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

QWidget *SettingsDialog::makeDataPage(const SettingsActions &actions)
{
    auto *widget = makeIntroPage(tr("数据"), tr("把当前缓冲区里的通道数据导出为 CSV。"
                                              "查看导入数据请使用左上角的「CSV 文件」模式。"),
                                 tr("导出 CSV…"), actions.exportCsv);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());

    // 通道方案：下位机发「#ID 代号」时按代号套用的通道名、单位，不接板子也能编辑
    if (actions.editChannelProfiles) {
        auto *profiles = new QPushButton(tr("通道模板…"), widget);
        profiles->setToolTip(tr("管理通道名称和单位，支持手动切换和 #ID 自动匹配"));
        connect(profiles, &QPushButton::clicked, this, [action = actions.editChannelProfiles] { action(); });
        layout->insertWidget(layout->count() - 1, profiles, 0, Qt::AlignLeft);
    }

    // 缓冲区大小：最多存多少帧。越大能往回翻、能导出的越多，占的内存也越多
    auto *row = new QHBoxLayout;
    auto *label = new QLabel(tr("缓冲区大小"), widget);
    auto *box = new QComboBox(widget);
    const qsizetype current = actions.bufferFrames ? actions.bufferFrames() : 200000;
    QList<qsizetype> choices = {200000, 500000, 1000000, 2000000, 5000000, 10000000};
    if (!choices.contains(current))
        choices.append(current);
    std::sort(choices.begin(), choices.end());
    for (qsizetype frames : choices)
        box->addItem(tr("%L1 帧").arg(frames), qlonglong(frames));
    box->setCurrentIndex(box->findData(qlonglong(current)));
    row->addWidget(label);
    row->addWidget(box);
    row->addStretch();
    auto *hint = new QLabel(tr("最多存多少帧，存满后最老的被挤掉。越大能往回翻、能导出的越多，占的内存也越多：\n"
                               "每个通道每帧 4 字节，100 万帧 × 10 个通道约 40 MB。改了马上生效，已经收到的数据留着"),
                            widget);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);
    connect(box, &QComboBox::activated, this, [actions, box] {
        if (actions.setBufferFrames)
            actions.setBufferFrames(qsizetype(box->currentData().toLongLong()));
    });
    layout->insertLayout(layout->count() - 1, row);
    layout->insertWidget(layout->count() - 1, hint);

    // function 最长延时：0 = 当场算(界面等它)；大于 0 = 放到后台线程算，界面不等，输出最多落后这么久
    auto *delayRow = new QHBoxLayout;
    auto *delayBox = new QComboBox(widget);
    const int currentDelay = actions.functionMaxDelay ? actions.functionMaxDelay() : 200;
    QList<int> delays = {0, 50, 100, 200, 500, 1000, 2000};
    if (!delays.contains(currentDelay))
        delays.append(currentDelay);
    std::sort(delays.begin(), delays.end());
    for (int ms : delays)
        delayBox->addItem(ms == 0 ? tr("0(同步计算)") : tr("%1 ms").arg(ms), ms);
    delayBox->setCurrentIndex(delayBox->findData(currentDelay));
    delayRow->addWidget(new QLabel(tr("function 最长延时"), widget));
    delayRow->addWidget(delayBox);
    delayRow->addStretch();
    auto *delayHint = new QLabel(tr("设成 0：每批数据都等 function 当场算完再往下走，脚本慢会卡界面。\n"
                                    "大于 0：function 放到后台线程算，界面不等它；输出通道比设备通道晚一点出现，"
                                    "用 function 输出的规则、通道发送也晚这么一点。后台跟不上、落后超过这个时间的帧就跳过不算(输出留空)，"
                                    "不会越拖越远。改了马上生效(function 会重新开始，ctx.state 清空)"),
                                 widget);
    delayHint->setProperty("role", "hint");
    delayHint->setWordWrap(true);
    HelpText::attach(delayHint);
    connect(delayBox, &QComboBox::activated, this, [actions, delayBox] {
        if (actions.setFunctionMaxDelay)
            actions.setFunctionMaxDelay(delayBox->currentData().toInt());
    });
    layout->insertLayout(layout->count() - 1, delayRow);
    layout->insertWidget(layout->count() - 1, delayHint);

    // 录制时同时存 CSV：缓冲区装不下的长时间记录，解析好的数据直接能用 Excel / Python 打开
    auto *recordCsv = new QCheckBox(tr("录制时同步导出 CSV"), widget);
    recordCsv->setToolTip(tr("将解析后的通道数据导出为与录制文件同名的 CSV"));
    recordCsv->setChecked(QSettings().value(QStringLiteral("data/recordCsv"), false).toBool());
    connect(recordCsv, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue(QStringLiteral("data/recordCsv"), on); });
    auto *recordHint = new QLabel(tr("「录制」本来就是边收边写盘(原始字节，.vxrec，回放时重新解析)，录多久都行，不受缓冲区限制。\n"
                                     "打开这一项，录制时再把每一帧的通道值(包括 function 算出来的)一行行写进同名的 .csv。"
                                     "列是开始录制时有的通道"),
                                  widget);
    recordHint->setProperty("role", "hint");
    recordHint->setWordWrap(true);
    HelpText::attach(recordHint);
    layout->insertWidget(layout->count() - 1, recordCsv);
    layout->insertWidget(layout->count() - 1, recordHint);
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
    connect(importButton, &QPushButton::clicked, this, [this, actions] { if (actions.importConfig && actions.importConfig()) accept(); });
    connect(restoreButton, &QPushButton::clicked, this, [this, actions] { if (actions.restoreImport && actions.restoreImport()) accept(); });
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
    auto *widget = page(tr("常规"), QString(), m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());

    // 平滑的两个总开关(原来纵轴平滑在每个波形的右键菜单里，收到这里统一管)
    m_timelineSmooth = new QCheckBox(tr("时间轴平滑"), widget);
    m_timelineSmooth->setChecked(Smoothing::timeline());
    m_timelineSmooth->setToolTip(tr("拖时间轴滑块、点滑轨、在滑条上滚滚轮时，画面平滑地跟过去；关了就直接到位"));
    layout->insertWidget(layout->count() - 1, m_timelineSmooth);
    m_axisSmooth = new QCheckBox(tr("纵轴平滑"), widget);
    m_axisSmooth->setChecked(Smoothing::axis());
    m_axisSmooth->setToolTip(tr("示波器、频谱图的自动纵轴范围变化时，在零点几秒内平滑过渡；关闭后立即切换"));
    layout->insertWidget(layout->count() - 1, m_axisSmooth);

    // 波形最高刷新率：屏幕 120 / 144 Hz、开着几个大示波器时，每次屏幕刷新都画很占主线程
    auto *fpsRow = new QHBoxLayout;
    fpsRow->addWidget(new QLabel(tr("示波器刷新率"), widget));
    m_waveformFps = new QComboBox(widget);
    m_waveformFps->setObjectName(QStringLiteral("waveformMaxFps"));
    m_waveformFps->addItem(tr("跟随屏幕刷新率"), 0);
    for (int fps : {120, 60, 30})
        m_waveformFps->addItem(tr("最高 %1 Hz").arg(fps), fps);
    const int currentFps = m_waveformFps->findData(Smoothing::waveformMaxFps());
    m_waveformFps->setCurrentIndex(currentFps >= 0 ? currentFps : 0);
    m_waveformFps->setToolTip(tr("示波器每秒最多绘制的次数。屏幕为 120 / 144 Hz 且打开多个大尺寸示波器时，每次屏幕刷新都绘制会占用较多资源，"
                                 "导致界面卡顿；设为 60 Hz 可显著降低开销，滚动仍然流畅。\n"
                                 "按屏幕刷新率的整数分之一绘制以保持节奏均匀：144 Hz 屏幕设为 60 Hz 时实际为 48 Hz"));
    fpsRow->addWidget(m_waveformFps);
    fpsRow->addStretch(1);
    layout->insertLayout(layout->count() - 1, fpsRow);

    // 界面语言：选项用各自语言的名字，换了语言也认得出
    auto *languageRow = new QHBoxLayout;
    languageRow->addWidget(new QLabel(tr("语言"), widget));
    m_language = new QComboBox(widget);
    for (const Language::Entry &entry : Language::available())
        m_language->addItem(entry.name, entry.code);
    m_language->setCurrentIndex(qMax(0, m_language->findData(Language::current())));
    m_language->setToolTip(tr("界面文字的语言，重启程序后生效。\n"
                              "添加其他语言：参照内置的英文翻译表编写「语言代码.json」，放入 %1")
                               .arg(QDir::toNativeSeparators(Language::userFolder())));
    languageRow->addWidget(m_language);
    languageRow->addStretch(1);
    layout->insertLayout(layout->count() - 1, languageRow);

    // 用户目录：统一存放本机数据与缓存（在线文件缓存、缩略图、触发导出、AI 数据、默认导出位置及默认日志目录）
    m_userDir = new QLineEdit(UserDirectory::path(), widget);
    m_userDir->setObjectName(QStringLiteral("userDirectoryEdit"));
    m_userDir->setPlaceholderText(tr("默认（使用系统默认位置）"));
    auto *chooseUserDir = new QPushButton(tr("选择…"), widget);
    connect(chooseUserDir, &QPushButton::clicked, this, [this] {
        const QString startDir = m_userDir->text().trimmed().isEmpty() ? UserDirectory::defaultExportsDir()
                                                                       : m_userDir->text().trimmed();
        const QString picked = QFileDialog::getExistingDirectory(this, tr("选择用户目录"), startDir);
        if (!picked.isEmpty())
            m_userDir->setText(picked);
    });
    auto *openUserDir = new QPushButton(tr("打开"), widget);
    openUserDir->setToolTip(tr("在系统文件管理器中打开当前用户目录"));
    connect(openUserDir, &QPushButton::clicked, this, [this] {
        const QString typed = m_userDir->text().trimmed();
        const QString dir = typed.isEmpty() ? QFileInfo(UserDirectory::remoteCacheDir()).absolutePath() : typed;
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    auto *resetUserDir = new QPushButton(tr("恢复默认"), widget);
    connect(resetUserDir, &QPushButton::clicked, this, [this] { m_userDir->clear(); });
    auto *userDirRow = new QHBoxLayout;
    userDirRow->addWidget(new QLabel(tr("用户目录"), widget));
    userDirRow->addWidget(m_userDir, 1);
    userDirRow->addWidget(chooseUserDir);
    userDirRow->addWidget(openUserDir);
    userDirRow->addWidget(resetUserDir);
    layout->insertLayout(layout->count() - 1, userDirRow);

    auto *userDirHint = new QLabel(
        tr("统一存放本机数据与缓存（在线文件缓存 remote-cache、缩略图缓存、触发自动导出、AI 对话与下载、默认录制与导出位置，"
           "以及未单独指定时的日志目录）；布局配置与插件仍保留在系统配置目录。修改后会自动迁移已有文件并更新文件区缓存路径。"),
        widget);
    userDirHint->setProperty("role", "hint");
    userDirHint->setWordWrap(true);
    HelpText::attach(userDirHint);
    layout->insertWidget(layout->count() - 1, userDirHint);
    return widget;
}

QWidget *SettingsDialog::makeLogPage()
{
    auto *widget = page(tr("日志"),
                        tr("日志都放在下面这个文件夹里，分三个子文件夹：「收发记录」是终端里的收发、自动化日志和提示，"
                           "按天分文件；「流程报告」是每次流程运行结束后的记录(开始结束时间、每一步、结果)，产线追溯用；"
                           "「运行日志」是软件自己的诊断记录，一直记、只留最近 7 天，遇到问题时发给开发者。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    int at = layout->count() - 1;  // 插在最后的弹簧前面

    // 文件夹：可以直接改，也可以「选择…」；「打开」在访达 / 资源管理器里打开
    m_logFolderWasCustom = LogSettings::isCustomFolder();
    m_initialLogFolder = LogSettings::folder();
    m_logFolder = new QLineEdit(m_initialLogFolder, widget);
    m_logFolder->setPlaceholderText(LogSettings::defaultFolder());
    auto *choose = new QPushButton(tr("选择…"), widget);
    connect(choose, &QPushButton::clicked, this, [this] {
        const QString picked = QFileDialog::getExistingDirectory(this, tr("日志文件夹"), m_logFolder->text());
        if (!picked.isEmpty())
            m_logFolder->setText(picked);
    });
    auto *open = new QPushButton(tr("打开"), widget);
    open->setToolTip(tr("在访达 / 资源管理器里打开日志文件夹"));
    connect(open, &QPushButton::clicked, this, [this] {
        const QString folder = m_logFolder->text().trimmed().isEmpty() ? LogSettings::defaultFolder()
                                                                       : m_logFolder->text().trimmed();
        QDir().mkpath(folder);
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    });
    auto *reset = new QPushButton(tr("恢复默认"), widget);
    connect(reset, &QPushButton::clicked, this, [this] { m_logFolder->setText(LogSettings::defaultFolder()); });
    auto *folderRow = new QHBoxLayout;
    folderRow->addWidget(new QLabel(tr("日志文件夹"), widget));
    folderRow->addWidget(m_logFolder, 1);
    folderRow->addWidget(choose);
    folderRow->addWidget(open);
    folderRow->addWidget(reset);
    layout->insertLayout(at++, folderRow);

    m_saveTraffic = new QCheckBox(tr("保存收发记录到文件"), widget);
    m_saveTraffic->setChecked(LogSettings::saveTraffic());
    m_saveTraffic->setToolTip(tr("终端里收到的(←)、发出的(→)、自动化日志(⚙)、提示(•)，每行带日期时间，按天一个文件，"
                                 "一个文件超过 50 MB 另起一个。收到的文字显示不过来时也照记；二进制波形帧不记"));
    layout->insertWidget(at++, m_saveTraffic);
    m_saveReports = new QCheckBox(tr("流程结束后自动保存运行报告"), widget);
    m_saveReports->setChecked(LogSettings::saveFlowReports());
    m_saveReports->setToolTip(tr("流程报告/年-月/ 里，文件名是「时间_流程名_结果.txt」"));
    layout->insertWidget(at++, m_saveReports);
    // 在软件里直接看：收发记录、流程报告、运行日志
    auto *view = new QPushButton(tr("查看日志…"), widget);
    view->setToolTip(tr("在软件里打开日志查看窗口(改了文件夹先点「确定」或「应用」)"));
    connect(view, &QPushButton::clicked, this, [this] { LogViewerDialog::open(this, LogViewerDialog::Kind::AppLog); });
    auto *viewRow = new QHBoxLayout;
    viewRow->addWidget(view);
    viewRow->addStretch(1);
    layout->insertLayout(at++, viewRow);
    return widget;
}

// 服务器：连着设备的同时再连一条到自己的服务器，数据传上去、可选让服务器下发命令
QWidget *SettingsDialog::makeServerPage(const SettingsActions &actions)
{
    auto *widget = page(tr("服务器"),
                        tr("连接设备的同时建立一条到自有服务器的连接：将设备数据上传(原样转发，或定期发送各通道的最新值)，"
                           "便于远程查看和存档；勾选「允许服务器下发命令」后，服务器发送的内容将作为命令转发给设备。\n"
                           "如需从服务器接收设备数据(设备将数据发送到服务器)，连接方式选择 MQTT / WebSocket / TCP 客户端即可，无需在此设置。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    int at = layout->count() - 1;
    const ServerBridge::Config config = actions.serverConfig ? actions.serverConfig() : ServerBridge::Config::load();

    auto *enabled = new QCheckBox(tr("转发到服务器"), widget);
    enabled->setObjectName(QStringLiteral("serverEnabled"));
    enabled->setChecked(config.enabled);
    layout->insertWidget(at++, enabled);

    auto *form = new QFormLayout;
    auto *kind = new QComboBox(widget);
    kind->addItem(tr("MQTT"), int(ServerBridge::Config::Kind::Mqtt));
#ifdef VELIX_HAS_WEBSOCKETS
    kind->addItem(tr("WebSocket"), int(ServerBridge::Config::Kind::WebSocket));
#endif
    kind->addItem(tr("TCP"), int(ServerBridge::Config::Kind::Tcp));
    kind->setCurrentIndex(qMax(0, kind->findData(int(config.kind))));
    auto *host = new QLineEdit(config.host, widget);
    host->setPlaceholderText(tr("服务器地址，例如 broker.example.com 或 192.168.1.10"));
    auto *port = new QSpinBox(widget);
    port->setRange(1, 65535);
    port->setValue(config.port);
    auto *url = new QLineEdit(config.url, widget);
    url->setPlaceholderText(QStringLiteral("ws://example.com:8080/velix"));
    auto *username = new QLineEdit(config.username, widget);
    auto *password = new QLineEdit(config.password, widget);
    password->setEchoMode(QLineEdit::Password);
    auto *clientId = new QLineEdit(config.clientId, widget);
    clientId->setPlaceholderText(QStringLiteral("velix-bridge"));
    auto *uploadTopic = new QLineEdit(config.uploadTopic, widget);
    auto *commandTopic = new QLineEdit(config.commandTopic, widget);
    auto *upload = new QComboBox(widget);
    upload->addItem(tr("原始字节流转发"), int(ServerBridge::Config::Upload::Raw));
    upload->addItem(tr("定时上传通道值 (JSON)"), int(ServerBridge::Config::Upload::Values));
    upload->addItem(tr("不上传"), int(ServerBridge::Config::Upload::Off));
    upload->setCurrentIndex(qMax(0, upload->findData(int(config.upload))));
    upload->setToolTip(tr("不上传时仅接收服务器下发命令；JSON 最新值格式：{\"time\": \"2026-11-21T10:00:00.123\", \"frame\": 1234, \"values\": {\"Speed\": 1500, …}}"));
    auto *interval = new QSpinBox(widget);
    interval->setRange(20, 60000);
    interval->setSuffix(tr(" ms"));
    interval->setValue(config.intervalMs);
    interval->setToolTip(tr("原样转发：攒这么久发一次(MQTT 一次一条消息)；最新值：隔这么久发一次"));
    auto *allowCommands = new QCheckBox(tr("允许服务器下发命令与远程控制"), widget);
    allowCommands->setToolTip(tr("普通字节原样转发至设备；若为结构化 JSON（{\"velixRpc\":1,\"id\":\"1\",\"tool\":\"...\",\"arguments\":{}}）"
                                 "则执行对应 Velix 工具（查状态、发指令、读写 Modbus、运行流程等）并回传结果"));
    allowCommands->setChecked(config.allowCommands);
    form->addRow(tr("协议"), kind);
    form->addRow(tr("地址"), host);
    form->addRow(tr("端口"), port);
    form->addRow(tr("WebSocket 地址"), url);
    form->addRow(tr("用户名"), username);
    form->addRow(tr("密码"), password);
    form->addRow(tr("客户端 ID"), clientId);
    form->addRow(tr("上传主题"), uploadTopic);
    form->addRow(tr("命令主题"), commandTopic);
    form->addRow(tr("上传内容"), upload);
    form->addRow(tr("间隔"), interval);
    form->addRow(QString(), allowCommands);
    layout->insertLayout(at++, form);
    auto *state = new QLabel(widget);
    state->setProperty("role", "hint");
    state->setWordWrap(true);
    layout->insertWidget(at++, state);
    auto refreshState = [state, actions] {
        state->setText(tr("当前状态：%1").arg(actions.serverState ? actions.serverState() : QString()));
    };
    refreshState();
    auto *timer = new QTimer(widget);
    connect(timer, &QTimer::timeout, widget, refreshState);
    timer->start(500);

    // 选了哪种协议就只显示它要填的
    auto updateRows = [=] {
        const auto k = ServerBridge::Config::Kind(kind->currentData().toInt());
        const bool mqtt = k == ServerBridge::Config::Kind::Mqtt;
        const bool ws = k == ServerBridge::Config::Kind::WebSocket;
        form->setRowVisible(host, !ws);
        form->setRowVisible(port, !ws);
        form->setRowVisible(url, ws);
        for (QWidget *row : {static_cast<QWidget *>(username), static_cast<QWidget *>(password),
                             static_cast<QWidget *>(clientId), static_cast<QWidget *>(uploadTopic),
                             static_cast<QWidget *>(commandTopic)})
            form->setRowVisible(row, mqtt);
        form->setRowVisible(interval, upload->currentData().toInt() != int(ServerBridge::Config::Upload::Off));
    };
    connect(kind, &QComboBox::currentIndexChanged, widget, [=](int) {
        // 换协议时端口改成常用的(没手改过的话)
        const auto k = ServerBridge::Config::Kind(kind->currentData().toInt());
        if (port->value() == 1883 && k == ServerBridge::Config::Kind::Tcp)
            port->setValue(9000);
        else if (port->value() == 9000 && k == ServerBridge::Config::Kind::Mqtt)
            port->setValue(1883);
        updateRows();
    });
    connect(upload, &QComboBox::currentIndexChanged, widget, updateRows);
    updateRows();

    m_applyServer = [=] {
        if (!actions.setServerConfig)
            return;
        ServerBridge::Config c = actions.serverConfig ? actions.serverConfig() : ServerBridge::Config();
        c.enabled = enabled->isChecked();
        c.kind = ServerBridge::Config::Kind(kind->currentData().toInt());
        c.host = host->text().trimmed();
        c.port = quint16(port->value());
        c.url = url->text().trimmed();
        c.username = username->text();
        c.password = password->text();
        c.clientId = clientId->text().trimmed();
        c.uploadTopic = uploadTopic->text().trimmed();
        c.commandTopic = commandTopic->text().trimmed();
        c.upload = ServerBridge::Config::Upload(upload->currentData().toInt());
        c.intervalMs = interval->value();
        c.allowCommands = allowCommands->isChecked();
        actions.setServerConfig(c);
    };
    return widget;
}

// 插件：加载了哪些、哪些加载不了(为什么)、插件文件夹在哪
QWidget *SettingsDialog::makePluginPage(const SettingsActions &actions)
{
    auto *widget = page(tr("插件"),
                        tr("其他开发者使用插件 SDK 编写的控件、协议和信号处理。点击「安装插件…」选择 .vxplugin 安装包，"
                           "或将编译好的动态库(Windows .dll、macOS .dylib)放入插件文件夹，重启后控件显示在「更多控件…」的「插件」分类中。\n"
                           "插件可读取通道数据并向设备发送命令：请仅安装可信的插件。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    int at = layout->count() - 1;
    const QString folder = PluginManager::defaultFolders().value(0);
    layout->insertWidget(at++, new PluginPackagePanel(folder, widget));
    auto *folderRow = new QHBoxLayout;
    auto *folderLabel = new QLabel(tr("插件文件夹：%1").arg(QDir::toNativeSeparators(folder)), widget);
    folderLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    folderLabel->setWordWrap(true);
    auto *open = new QPushButton(tr("打开"), widget);
    connect(open, &QPushButton::clicked, this, [folder] {
        QDir().mkpath(folder);
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
    });
    folderRow->addWidget(folderLabel, 1);
    folderRow->addWidget(open);
    layout->insertLayout(at++, folderRow);
    const QStringList loaded = actions.pluginsLoaded ? actions.pluginsLoaded() : QStringList();
    const QStringList errors = actions.pluginErrors ? actions.pluginErrors() : QStringList();
    auto *loadedLabel = new QLabel(loaded.isEmpty() ? tr("未加载插件") : tr("已加载：\n%1").arg(loaded.join(QLatin1Char('\n'))),
                                   widget);
    loadedLabel->setWordWrap(true);
    loadedLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->insertWidget(at++, loadedLabel);
    if (!errors.isEmpty()) {
        auto *errorLabel = new QLabel(tr("加载失败：\n%1").arg(errors.join(QLatin1Char('\n'))), widget);
        errorLabel->setProperty("role", "hint");
        errorLabel->setProperty("error", true);
        errorLabel->setWordWrap(true);
        errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->insertWidget(at++, errorLabel);
    }
    // 插件崩溃后停用的：列出来，可以重新启用(下次启动时加载)
    const QStringList disabled = PluginManager::disabledPlugins();
    if (!disabled.isEmpty()) {
        auto *disabledRow = new QHBoxLayout;
        auto *disabledLabel = new QLabel(tr("已停用：\n%1").arg(disabled.join(QLatin1Char('\n'))), widget);
        disabledLabel->setWordWrap(true);
        disabledLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *enable = new QPushButton(tr("全部重新启用"), widget);
        connect(enable, &QPushButton::clicked, this, [disabledLabel, enable] {
            PluginManager::setDisabledPlugins({});
            disabledLabel->setText(tr("已重新启用，下次启动时加载。"));
            enable->setEnabled(false);
        });
        disabledRow->addWidget(disabledLabel, 1);
        disabledRow->addWidget(enable, 0, Qt::AlignTop);
        layout->insertLayout(at++, disabledRow);
    }
    layout->insertWidget(at++, makeDeveloperModeCard(widget));
    auto *safeHint = new QLabel(tr("插件导致程序无法启动时，可在启动时按住 Shift 进入安全模式，本次不加载任何插件。"), widget);
    safeHint->setProperty("role", "note");
    safeHint->setWordWrap(true);
    layout->insertWidget(at++, safeHint);
    return widget;
}

// 开发者模式：直接加载插件的编译目录，改了代码重新编译、重新启动就能看到(「应用」「确定」时保存，重新启动后生效)
QWidget *SettingsDialog::makeDeveloperModeCard(QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("developerModeCard"));
    card->setProperty("role", "flowStatus");
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    auto *enabled = new QCheckBox(tr("开发者模式"), card);
    enabled->setChecked(PluginManager::developerMode());
    auto *note = new QLabel(tr("启动时直接加载下列开发文件夹(插件的编译目录)中的插件库，无需打包安装。"
                               "重新编译后点击「重新启动」即可看到修改；与已安装插件类型名相同时，优先加载开发文件夹中的版本。"),
                            card);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    auto *folders = new QListWidget(card);
    folders->setObjectName(QStringLiteral("developerFolders"));
    folders->setMaximumHeight(96);
    for (const QString &folder : PluginManager::developerFolders())
        folders->addItem(QDir::toNativeSeparators(folder));
    auto *add = new QPushButton(tr("添加文件夹…"), card);
    auto *remove = new QPushButton(tr("移除"), card);
    auto *restart = new QPushButton(tr("重新启动"), card);
    restart->setProperty("role", "primary");
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch();
    buttons->addWidget(restart);
    cardLayout->addWidget(enabled);
    cardLayout->addWidget(note);
    cardLayout->addWidget(folders);
    cardLayout->addLayout(buttons);

    m_applyDeveloper = [enabled, folders] {
        QStringList list;
        for (int i = 0; i < folders->count(); ++i)
            list << QDir::fromNativeSeparators(folders->item(i)->text());
        PluginManager::setDeveloperFolders(list);
        PluginManager::setDeveloperMode(enabled->isChecked());
    };
    auto updateState = [enabled, folders, add, remove] {
        const bool on = enabled->isChecked();
        folders->setEnabled(on);
        add->setEnabled(on);
        remove->setEnabled(on && folders->currentRow() >= 0);
    };
    connect(enabled, &QCheckBox::toggled, this, updateState);
    connect(folders, &QListWidget::currentRowChanged, this, updateState);
    connect(add, &QPushButton::clicked, this, [this, folders] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("选择插件的编译目录"));
        if (folder.isEmpty() || !folders->findItems(QDir::toNativeSeparators(folder), Qt::MatchExactly).isEmpty())
            return;
        folders->addItem(QDir::toNativeSeparators(folder));
    });
    connect(remove, &QPushButton::clicked, this, [folders] { delete folders->takeItem(folders->currentRow()); });
    // 先保存整个设置窗口(跟「确定」一样)，再重新启动
    connect(restart, &QPushButton::clicked, this, [this] {
        if (m_applyAll && m_applyAll()) {
            accept();
            restartApplication();
        }
    });
    updateState();
    return card;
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

void SettingsDialog::selectAiPage()
{
    if (m_aiPageRow >= 0 && m_categories)
        m_categories->setCurrentRow(m_aiPageRow);
}

QWidget *SettingsDialog::makeAiPage()
{
    auto *widget = page(
        tr("AI 助手"),
        tr("接入你自己购买的 API Key（支持 OpenAI 兼容接口和 Anthropic Claude，也支持本地 Ollama）。"
           "默认不导出 API Key。仅在导出配置时同时选择 AI 助手配置和包含敏感信息，才会明文写入密钥。"),
        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());

    const Ai::Config current = Ai::Config::load();
    auto *form = new QFormLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);

    auto *providerBox = new QComboBox(widget);
    for (const Ai::ProviderPreset &p : Ai::Config::presets())
        providerBox->addItem(p.name, p.id);
    providerBox->setCurrentIndex(qMax(0, providerBox->findData(current.providerId)));

    auto *formatBox = new QComboBox(widget);
    formatBox->addItem(tr("OpenAI 兼容 (/chat/completions)"), int(Ai::ApiFormat::OpenAi));
    formatBox->addItem(tr("Anthropic (/v1/messages)"), int(Ai::ApiFormat::Anthropic));
    formatBox->setCurrentIndex(qMax(0, formatBox->findData(int(current.format))));

    auto *baseUrlEdit = new QLineEdit(current.baseUrl, widget);
    baseUrlEdit->setPlaceholderText(QStringLiteral("https://api.deepseek.com/v1"));

    auto *apiKeyEdit = new QLineEdit(current.apiKey, widget);
    apiKeyEdit->setEchoMode(QLineEdit::Password);
    apiKeyEdit->setPlaceholderText(tr("sk-...（本地 Ollama 可留空）"));
    auto *toggleKeyBtn = new QPushButton(tr("显示"), widget);
    toggleKeyBtn->setProperty("size", "small");
    connect(toggleKeyBtn, &QPushButton::clicked, widget, [apiKeyEdit, toggleKeyBtn] {
        const bool hidden = apiKeyEdit->echoMode() == QLineEdit::Password;
        apiKeyEdit->setEchoMode(hidden ? QLineEdit::Normal : QLineEdit::Password);
        toggleKeyBtn->setText(hidden ? tr("隐藏") : tr("显示"));
    });
    auto *keyRow = new QHBoxLayout;
    keyRow->setContentsMargins(0, 0, 0, 0);
    keyRow->addWidget(apiKeyEdit, 1);
    keyRow->addWidget(toggleKeyBtn);

    auto *modelEdit = new QLineEdit(current.model, widget);
    modelEdit->setPlaceholderText(QStringLiteral("deepseek-chat"));

    auto *extraPromptEdit = new QPlainTextEdit(current.extraSystemPrompt, widget);
    extraPromptEdit->setPlaceholderText(tr("可选；例如补充你的下位机协议约定、常用指令或项目背景"));
    extraPromptEdit->setFixedHeight(84);

    // 切换服务商预设时自动填充接口格式、地址和默认模型（自定义除外）
    connect(providerBox, &QComboBox::activated, widget, [=] {
        const Ai::ProviderPreset p = Ai::Config::presetById(providerBox->currentData().toString());
        if (p.id == QLatin1String("custom"))
            return;
        formatBox->setCurrentIndex(qMax(0, formatBox->findData(int(p.format))));
        baseUrlEdit->setText(p.baseUrl);
        modelEdit->setText(p.defaultModel);
    });

    auto readConfig = [=]() -> Ai::Config {
        Ai::Config cfg = Ai::Config::load();
        cfg.providerId = providerBox->currentData().toString();
        cfg.format = Ai::ApiFormat(formatBox->currentData().toInt());
        cfg.baseUrl = baseUrlEdit->text().trimmed();
        cfg.apiKey = apiKeyEdit->text().trimmed();
        cfg.model = modelEdit->text().trimmed();
        cfg.extraSystemPrompt = extraPromptEdit->toPlainText();
        return cfg;
    };

    auto *testBtn = new QPushButton(tr("测试连接"), widget);
    auto *testStatus = new QLabel(widget);
    testStatus->setProperty("role", "hint");
    testStatus->setWordWrap(true);
    auto *testClient = new Ai::Client(widget);
    connect(testClient, &Ai::Client::responseFinished, widget, [testBtn, testStatus](const Ai::Message &msg) {
        testBtn->setEnabled(true);
        testStatus->setProperty("error", false);
        Theme::repolish(testStatus);
        testStatus->setText(tr("连接成功：%1").arg(msg.content.trimmed().left(80)));
    });
    connect(testClient, &Ai::Client::errorOccurred, widget, [testBtn, testStatus](const QString &err) {
        testBtn->setEnabled(true);
        testStatus->setProperty("error", true);
        Theme::repolish(testStatus);
        testStatus->setText(tr("连接失败：%1").arg(err));
    });
    connect(testBtn, &QPushButton::clicked, widget, [readConfig, testBtn, testStatus, testClient] {
        const Ai::Config cfg = readConfig();
        QString reason;
        if (!cfg.isReady(&reason)) {
            testStatus->setProperty("error", true);
            Theme::repolish(testStatus);
            testStatus->setText(reason);
            return;
        }
        testBtn->setEnabled(false);
        testStatus->setProperty("error", false);
        Theme::repolish(testStatus);
        testStatus->setText(tr("正在测试连接…"));
        testClient->testConnection(cfg);
    });

    auto *testRow = new QHBoxLayout;
    testRow->setContentsMargins(0, 0, 0, 0);
    testRow->addWidget(testBtn);
    testRow->addWidget(testStatus, 1);

    form->addRow(tr("服务商预设"), providerBox);
    form->addRow(tr("接口协议"), formatBox);
    form->addRow(tr("接口地址"), baseUrlEdit);
    form->addRow(tr("API Key"), keyRow);
    form->addRow(tr("模型名称"), modelEdit);
    form->addRow(tr("附加提示词"), extraPromptEdit);
    form->addRow(QString(), testRow);

    layout->insertLayout(layout->count() - 1, form);

    m_applyAi = [readConfig] { readConfig().save(); };
    return widget;
}

namespace {
class RemoteQr final : public QWidget
{
public:
    explicit RemoteQr(QWidget *parent) : QWidget(parent)
    {
        setFixedSize(172, 172);
    }

    void setUrl(const QString &url)
    {
        if (url == m_url) return;
        m_url = url;
        uint8_t temporary[sizeof(m_code)];
        m_size = !url.isEmpty() && qrcodegen_encodeText(url.toUtf8().constData(), temporary, m_code,
                     qrcodegen_Ecc_MEDIUM, 1, kVersion, qrcodegen_Mask_AUTO, true)
                 ? qrcodegen_getSize(m_code) : 0;
        update();
    }

    bool available() const { return m_size > 0; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (!available()) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        const QColor paper("#dce9f7"), ink("#101e34"), accent("#1552a2");
        p.setBrush(paper);
        p.drawRoundedRect(QRectF(rect()), 15, 15);

        // 保留四格扫码静区。按实际屏幕像素对齐每条边，避免缩放低分辨率位图。
        const qreal dpr = devicePixelRatioF();
        const qreal cell = qreal(width()) / (m_size + 8);
        auto edge = [=](int i) { return qRound((i + 4) * cell * dpr) / dpr; };
        auto box = [&](int x, int y, int n) {
            return QRectF(QPointF(edge(x), edge(y)), QPointF(edge(x + n), edge(y + n)));
        };
        auto dark = [&](int x, int y) { return qrcodegen_getModule(m_code, x, y); };
        const int far = m_size - 7;
        p.setBrush(ink);
        for (int y = 0; y < m_size; ++y) {
            for (int x = 0; x < m_size; ++x) {
                if ((y < 7 && (x < 7 || x >= far)) || (y >= far && x < 7) || !dark(x, y))
                    continue;
                const auto r = box(x, y, 1);
                const auto radius = cell * 0.24;
                p.drawRoundedRect(r, radius, radius);
                // 相邻深色格连成一体，只在外角留圆角。
                if (dark(x + 1, y))
                    p.fillRect(QRectF(r.center().x(), r.top(), r.width(), r.height()), ink);
                if (dark(x, y + 1))
                    p.fillRect(QRectF(r.left(), r.center().y(), r.width(), r.height()), ink);
            }
        }
        for (const QPoint pos : {QPoint(0, 0), QPoint(far, 0), QPoint(0, far)}) {
            auto ring = [&](int inset, qreal radius, QColor color) {
                p.setBrush(color);
                p.drawRoundedRect(box(pos.x() + inset, pos.y() + inset, 7 - 2 * inset),
                                  radius * cell, radius * cell);
            };
            ring(0, 1.65, accent);
            ring(1, 0.85, paper);
            ring(2, 0.6, accent);
        }
    }

private:
    static constexpr int kVersion = 10;
    uint8_t m_code[qrcodegen_BUFFER_LEN_FOR_VERSION(kVersion)]{};
    QString m_url;
    int m_size = 0;
};
} // namespace

QWidget *SettingsDialog::makeRemotePage(const SettingsActions &actions)
{
    auto *widget = page(tr("远程控制"), tr("通过浏览器、另一台 Velix 或 MCP 客户端访问本机工作台。"), m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    const Ai::McpBridgeServer::Config currentMcp =
        actions.mcpConfig ? actions.mcpConfig() : Ai::McpBridgeServer::Config::load();

    auto *mcpForm = new QFormLayout;
    mcpForm->setHorizontalSpacing(12);
    mcpForm->setVerticalSpacing(10);

    auto *mcpEnabled = new QCheckBox(tr("启用远程控制与 MCP 服务"), widget);
    mcpEnabled->setChecked(currentMcp.enabled);

    auto *mcpAllowLan = new QCheckBox(tr("允许局域网访问（手机和其他电脑可使用访问密钥连接）"), widget);
    mcpAllowLan->setChecked(currentMcp.allowLan);

    auto *mcpPort = new QSpinBox(widget);
    mcpPort->setRange(1024, 65535);
    mcpPort->setValue(currentMcp.port > 0 ? currentMcp.port : Ai::McpBridgeServer::kDefaultPort);
    mcpPort->setFixedWidth(120);

    auto *mcpAllowWrite = new QCheckBox(tr("允许写入配置与控制设备（关闭时仅开放只读查询）"), widget);
    mcpAllowWrite->setChecked(currentMcp.allowWrite);

    auto *mcpToken = new QLineEdit(RemoteAccess::valid(currentMcp.accessKey)
                                  ? currentMcp.accessKey : RemoteAccess::generate(), widget);
    mcpToken->setReadOnly(true);
    auto *copyKey = new QPushButton(tr("复制密钥"), widget);
    auto *rotate = new QPushButton(tr("重置密钥"), widget);
    copyKey->setProperty("size", "small");
    rotate->setProperty("size", "small");
    rotate->setToolTip(tr("应用后旧密钥、MCP 凭据和公网分享链接将失效，已连接的客户端需要重新连接"));
    auto *keyHint = new QLabel(tr("局域网和公网共用此密钥。请与分享链接分开发送。"), widget);
    keyHint->setProperty("role", "hint");
    keyHint->setWordWrap(true);
    connect(copyKey, &QPushButton::clicked, widget, [=] {
        QGuiApplication::clipboard()->setText(mcpToken->text());
        const auto active = actions.mcpConfig ? actions.mcpConfig() : currentMcp;
        keyHint->setText(mcpToken->text() == active.accessKey ? tr("访问密钥已复制，请妥善保管。")
                                                                : tr("新密钥已复制，应用设置后生效。"));
    });
    connect(rotate, &QPushButton::clicked, widget, [=] {
        mcpToken->setText(RemoteAccess::generate());
        keyHint->setText(tr("等待应用。旧密钥、MCP 凭据和公网链接将失效，现有连接将断开。"));
    });
    auto *tokenRow = new QHBoxLayout;
    tokenRow->setContentsMargins(0, 0, 0, 0);
    tokenRow->setSpacing(6);
    tokenRow->addWidget(mcpToken, 1);
    mcpToken->setEchoMode(QLineEdit::Password);
    auto *showToken = new QPushButton(tr("显示"), widget);
    showToken->setCheckable(true);
    showToken->setProperty("size", "small");
    connect(showToken, &QPushButton::toggled, widget, [=](bool visible) {
        mcpToken->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        showToken->setText(visible ? tr("隐藏") : tr("显示"));
    });
    tokenRow->addWidget(showToken);
    tokenRow->addWidget(copyKey);
    tokenRow->addWidget(rotate);

    auto *mcpStatus = new QLabel(actions.mcpState ? actions.mcpState() : tr("未启用"), widget);
    mcpStatus->setProperty("role", "hint");
    mcpStatus->setWordWrap(true);

    auto *lanBox = new QComboBox(widget);
    lanBox->setToolTip(tr("仅用于打开和复制地址，不限制服务监听的网卡。所选地址不可用时自动回退。"));
    auto *refreshLan = new QPushButton(tr("刷新"), widget);
    auto *lanRow = new QHBoxLayout;
    lanRow->addWidget(lanBox, 1);
    lanRow->addWidget(refreshLan);
    auto fillLan = [lanBox](const QString &selected) {
        QStringList labels;
        const auto ips = Ai::McpBridgeServer::localLanAddresses(&labels);
        lanBox->clear();
        lanBox->addItem(ips.isEmpty() ? tr("自动 · 仅本机") : tr("自动 · %1 (%2)").arg(ips.first(), labels.first()), QString());
        for (int i = 0; i < ips.size(); ++i)
            lanBox->addItem(QStringLiteral("%1 (%2)").arg(ips.at(i), labels.at(i)), ips.at(i));
        if (!selected.isEmpty() && !ips.contains(selected))
            lanBox->addItem(tr("%1 不可用 · 暂用自动").arg(selected), selected);
        lanBox->setCurrentIndex(lanBox->findData(selected));
    };
    fillLan(currentMcp.lanIp);
    lanBox->setEnabled(currentMcp.allowLan);
    refreshLan->setEnabled(currentMcp.allowLan);
    connect(mcpAllowLan, &QCheckBox::toggled, lanBox, &QWidget::setEnabled);
    connect(mcpAllowLan, &QCheckBox::toggled, refreshLan, &QWidget::setEnabled);
    connect(refreshLan, &QPushButton::clicked, widget, [=] { fillLan(lanBox->currentData().toString()); });

#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    auto *share = new QCheckBox(tr("启用公网中转"), widget);
    share->setChecked(currentMcp.publicEnabled);
    auto *provider = new QComboBox(widget);
    provider->addItem(Ai::McpBridgeServer::Config{}.relayBase().isEmpty()
                      ? tr("官方中转（暂未配置）") : tr("官方中转"));
    provider->addItem(tr("自建中转"));
    provider->setCurrentIndex(currentMcp.selfHosted ? 1 : 0);
    auto *server = new QLineEdit(currentMcp.relayUrl, widget);
    server->setPlaceholderText("relay.example.com");
    auto *hostKey = new QLineEdit(currentMcp.relayHostKey, widget);
    hostKey->setEchoMode(QLineEdit::Password);
    hostKey->setPlaceholderText(tr("服务器注册密钥，仅现场端使用"));
    auto *showHostKey = new QPushButton(tr("显示"), widget);
    showHostKey->setCheckable(true);
    showHostKey->setProperty("size", "small");
    connect(showHostKey, &QPushButton::toggled, widget, [=](bool visible) {
        hostKey->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        showHostKey->setText(visible ? tr("隐藏") : tr("显示"));
    });
    auto *hostKeyRow = new QHBoxLayout;
    hostKeyRow->setContentsMargins(0, 0, 0, 0);
    hostKeyRow->setSpacing(6);
    hostKeyRow->addWidget(hostKey, 1);
    hostKeyRow->addWidget(showHostKey);
    auto *relayWrite = new QCheckBox(tr("允许公网控制设备和写入配置（需同时开启写入权限）"), widget);
    relayWrite->setChecked(currentMcp.relayWrite && currentMcp.allowWrite);
    relayWrite->setEnabled(currentMcp.allowWrite);
    connect(mcpAllowWrite, &QCheckBox::toggled, widget, [=](bool on) {
        relayWrite->setEnabled(on);
        if (!on) relayWrite->setChecked(false);
    });
    connect(share, &QCheckBox::toggled, widget, [=](bool on) {
        if (on) mcpEnabled->setChecked(true);
        else relayWrite->setChecked(false);
    });
    connect(mcpEnabled, &QCheckBox::toggled, widget, [=](bool on) {
        if (!on) share->setChecked(false);
    });
#endif
    auto readMcpConfig = [=]() -> Ai::McpBridgeServer::Config {
        Ai::McpBridgeServer::Config cfg;
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
        cfg.publicEnabled = share->isChecked();
        cfg.relayWrite = cfg.publicEnabled && relayWrite->isChecked();
        cfg.selfHosted = provider->currentIndex() == 1;
        cfg.relayUrl = server->text().trimmed();
        cfg.relayHostKey = hostKey->text().trimmed();
#endif
        cfg.enabled = mcpEnabled->isChecked();
        cfg.lanIp = lanBox->currentData().toString();
        cfg.allowLan = mcpAllowLan->isChecked();
        cfg.port = quint16(mcpPort->value());
        cfg.allowWrite = mcpAllowWrite->isChecked();
        cfg.accessKey = mcpToken->text();
        cfg.requireLocalKey = currentMcp.requireLocalKey;
        return cfg;
    };

    auto preferredHost = [](const Ai::McpBridgeServer::Config &cfg) -> QString {
        return cfg.preferredHost(Ai::McpBridgeServer::localLanAddresses());
    };

    auto *openWebBtn = new QPushButton(tr("打开网页控制台"), widget);
    openWebBtn->setProperty("size", "small");
    auto *copyWebBtn = new QPushButton(tr("复制网页地址"), widget);
    copyWebBtn->setProperty("size", "small");
    auto *copyUrlBtn = new QPushButton(tr("复制 MCP 地址"), widget);
    copyUrlBtn->setProperty("size", "small");
    auto *copyJsonBtn = new QPushButton(tr("复制 MCP 配置 (JSON)"), widget);
    copyJsonBtn->setProperty("size", "small");
    auto *copyFeedback = new QLabel(widget);
    copyFeedback->setProperty("role", "hint");

    connect(openWebBtn, &QPushButton::clicked, widget, [readMcpConfig, preferredHost] {
        const auto cfg = readMcpConfig();
        QDesktopServices::openUrl(QUrl(cfg.webUrl(0, preferredHost(cfg))));
    });
    connect(copyWebBtn, &QPushButton::clicked, widget, [readMcpConfig, preferredHost, copyFeedback] {
        const auto cfg = readMcpConfig();
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(cfg.webUrl(0, preferredHost(cfg)));
        copyFeedback->setText(tr("已复制网页地址"));
    });
    connect(copyUrlBtn, &QPushButton::clicked, widget, [readMcpConfig, preferredHost, copyFeedback] {
        const auto cfg = readMcpConfig();
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(cfg.endpointUrl(0, preferredHost(cfg)));
        copyFeedback->setText(tr("已复制 MCP 地址"));
    });
    connect(copyJsonBtn, &QPushButton::clicked, widget, [readMcpConfig, preferredHost, copyFeedback] {
        const auto cfg = readMcpConfig();
        QJsonObject server{
            {QStringLiteral("url"), cfg.endpointUrl(0, preferredHost(cfg))},
        };
        if (!cfg.directToken().isEmpty()) {
            server.insert(QStringLiteral("headers"), QJsonObject{
                {QStringLiteral("Authorization"), QStringLiteral("Bearer %1").arg(cfg.directToken())},
            });
        }
        const QJsonObject root{{QStringLiteral("mcpServers"), QJsonObject{{QStringLiteral("velix"), server}}}};
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented)));
        copyFeedback->setText(tr("已复制 MCP 配置，请妥善保管 MCP 凭据"));
    });

    auto section = [=](const QString &title) {
        auto *label = new QLabel(title, widget);
        label->setObjectName(QStringLiteral("settingsSectionTitle"));
        layout->insertWidget(layout->count() - 1, label);
        return label;
    };
    section(tr("服务设置"));
    mcpForm->addRow(QString(), mcpEnabled);
    mcpForm->addRow(QString(), mcpAllowLan);
    mcpForm->addRow(tr("局域网 IP"), lanRow);
    mcpForm->addRow(tr("监听端口"), mcpPort);
    mcpForm->addRow(tr("状态"), mcpStatus);
    layout->insertLayout(layout->count() - 1, mcpForm);

    section(tr("访问安全"));
    auto *security = new QFormLayout;
    security->addRow(tr("权限"), mcpAllowWrite);
    security->addRow(tr("访问密钥"), tokenRow);
    security->addRow(QString(), keyHint);
    layout->insertLayout(layout->count() - 1, security);


#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    section(tr("公网访问"));
    layout->insertWidget(layout->count() - 1, share);
    auto *relayBox = new QWidget(widget);
    auto *relayLayout = new QHBoxLayout(relayBox);
    relayLayout->setContentsMargins(0, 0, 0, 0);
    auto *form = new QFormLayout;
    auto *link = new QLineEdit(widget);
    link->setReadOnly(true);
    auto *copyLink = new QPushButton(tr("复制链接"), widget);
    auto *linkRow = new QHBoxLayout;
    linkRow->addWidget(link, 1);
    linkRow->addWidget(copyLink);
    form->addRow(tr("中转服务"), provider);
    form->addRow(tr("服务地址"), server);
    form->addRow(tr("注册密钥"), hostKeyRow);
    form->addRow(tr("分享链接"), linkRow);
    form->addRow(relayWrite);
    auto *relayHint = new QLabel(widget);
    relayHint->setWordWrap(true);
    relayHint->setProperty("role", "hint");
    form->addRow(relayHint);
    auto *relayQr = new RemoteQr(widget);
    relayQr->setAccessibleName(tr("公网分享二维码"));
    relayLayout->addLayout(form, 1);
    relayLayout->addWidget(relayQr);
    layout->insertWidget(layout->count() - 1, relayBox);
    auto refreshRelay = [=] {
        relayBox->setVisible(share->isChecked());
        if (!share->isChecked()) return;
        const auto cfg = readMcpConfig();
        form->setRowVisible(server, cfg.selfHosted);
        form->setRowVisible(hostKeyRow, cfg.selfHosted);
        const auto url = cfg.shareUrl();
        link->setText(url);
        link->setCursorPosition(0);
        copyLink->setEnabled(!url.isEmpty());
        relayQr->setUrl(url);
        relayQr->setVisible(relayQr->available());
        relayHint->setText(!url.isEmpty() ? tr("应用后生效。扫码或打开链接，再单独输入访问密钥。仅在可信服务器上使用网页版。")
                           : cfg.selfHosted ? tr("请填写中转域名或 HTTPS 根地址，例如 relay.example.com")
                                            : tr("官方中转暂未配置，可选择自建中转。"));
    };
    connect(share, &QCheckBox::toggled, widget, refreshRelay);
    connect(provider, &QComboBox::currentIndexChanged, widget, refreshRelay);
    connect(server, &QLineEdit::textChanged, widget, refreshRelay);
    connect(mcpToken, &QLineEdit::textChanged, widget, refreshRelay);
    connect(copyLink, &QPushButton::clicked, widget, [=] {
        QGuiApplication::clipboard()->setText(link->text());
        relayHint->setText(tr("链接已复制，未包含密钥。"));
    });
    refreshRelay();
#endif
    auto *access = new QHBoxLayout;
    auto *links = new QVBoxLayout;
    auto addTitle = [=](const QString &text) {
        auto *title = new QLabel(text, widget);
        title->setObjectName(QStringLiteral("settingsSectionTitle"));
        links->addWidget(title);
    };
    auto addLink = [=](QPushButton *first, QPushButton *second) {
        auto *url = new QLabel(widget);
        url->setTextInteractionFlags(Qt::TextSelectableByMouse);
        links->addWidget(url);
        auto *buttons = new QHBoxLayout;
        buttons->addWidget(first);
        buttons->addWidget(second);
        buttons->addStretch();
        links->addLayout(buttons);
        return url;
    };
    addTitle(tr("网页控制台"));
    auto *webUrl = addLink(openWebBtn, copyWebBtn);
    addTitle(tr("MCP 接入"));
    auto *mcpUrl = addLink(copyUrlBtn, copyJsonBtn);
    copyJsonBtn->setToolTip(tr("配置包含 MCP 凭据，请仅粘贴到受信任的客户端。"));
    access->addLayout(links, 1);
    auto *qr = new RemoteQr(widget);
    qr->setAccessibleName(tr("网页控制台二维码"));
    qr->setToolTip(tr("二维码仅包含网页地址，不包含访问密钥。"));
    auto *qrHint = new QLabel(widget);
    qrHint->setProperty("role", "hint");
    qrHint->setAlignment(Qt::AlignCenter);
    qrHint->setWordWrap(true);
    qrHint->setFixedWidth(188);
    auto *scan = new QVBoxLayout;
    scan->addWidget(qr, 0, Qt::AlignHCenter);
    scan->addWidget(qrHint);
    access->addLayout(scan);
    layout->insertLayout(layout->count() - 1, access);
    layout->insertWidget(layout->count() - 1, copyFeedback);
    copyFeedback->hide();
    connect(copyWebBtn, &QPushButton::clicked, copyFeedback, &QWidget::show);
    connect(copyUrlBtn, &QPushButton::clicked, copyFeedback, &QWidget::show);
    connect(copyJsonBtn, &QPushButton::clicked, copyFeedback, &QWidget::show);

    auto *online = section(tr("在线客户端"));
    auto *clients = new QTableWidget(0, 3, widget);
    clients->setHorizontalHeaderLabels({tr("来源 IP"), tr("客户端类型"), tr("最后活动")});
    clients->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    clients->verticalHeader()->hide();
    clients->setEditTriggers(QAbstractItemView::NoEditTriggers);
    clients->setSelectionBehavior(QAbstractItemView::SelectRows);
    clients->setMaximumHeight(170);
    clients->setMinimumHeight(112);
    layout->insertWidget(layout->count() - 1, clients);
    auto *empty = new QLabel(tr("暂无在线客户端"), widget);
    layout->insertWidget(layout->count() - 1, empty);
    auto *hint = new QLabel(tr("显示最近 %1 秒内通过访问校验的客户端。同一 IP 下的同类客户端可能合并显示。")
        .arg(Ai::McpBridgeServer::kActiveSeconds), widget);
    hint->setWordWrap(true);
    hint->setProperty("role", "hint");
    layout->insertWidget(layout->count() - 1, hint);

    auto updateLinks = [=] {
        const auto cfg = readMcpConfig();
        const auto host = preferredHost(cfg);
        const auto url = cfg.webUrl(0, host);
        webUrl->setText(url);
        mcpUrl->setText(cfg.endpointUrl(0, host));
        const auto running = actions.mcpConfig ? actions.mcpConfig() : currentMcp;
        const bool applied = actions.mcpListening && actions.mcpListening()
            && running.port == cfg.port && running.allowLan == cfg.allowLan && cfg.enabled;
        const bool show = applied && cfg.allowLan && host != "127.0.0.1";
        if (show) qr->setUrl(url);
        qr->setVisible(show && qr->available());
        qrHint->setText(!cfg.enabled ? tr("请先启用远程服务") :
                        !cfg.allowLan ? tr("启用局域网访问后可扫码") :
                        !applied ? tr("请应用设置并确认服务已启动") :
                        !show ? tr("暂无可用的局域网地址") : tr("同一局域网内扫码连接"));
    };
    auto updateClients = [=] {
        if (!actions.mcpClients) return;
        const auto rows = actions.mcpClients();
        online->setText(tr("在线客户端 · %1").arg(rows.size()));
        clients->setVisible(!rows.isEmpty());
        empty->setVisible(rows.isEmpty());
        clients->setRowCount(rows.size());
        for (int i = 0; i < rows.size(); ++i) {
            const auto &c = rows.at(i);
            const auto seconds = c.lastSeen.elapsed() / 1000;
            const QStringList values{c.address, c.kind, seconds ? tr("%1 秒前").arg(seconds) : tr("刚刚")};
            for (int col = 0; col < 3; ++col) {
                if (!clients->item(i, col)) clients->setItem(i, col, new QTableWidgetItem);
                clients->item(i, col)->setText(values.at(col));
            }
        }
    };
    connect(mcpEnabled, &QCheckBox::toggled, widget, updateLinks);
    connect(mcpAllowLan, &QCheckBox::toggled, widget, updateLinks);
    connect(mcpPort, &QSpinBox::valueChanged, widget, updateLinks);
    connect(lanBox, &QComboBox::currentIndexChanged, widget, updateLinks);
    auto *timer = new QTimer(widget);
    connect(timer, &QTimer::timeout, widget, [=] {
        if (!widget->isVisible()) return;
        if (actions.mcpState) mcpStatus->setText(actions.mcpState());
        updateClients();
    });
    timer->start(1000);
    updateLinks();
    updateClients();
    m_applyRemote = [=] {
        const auto cfg = readMcpConfig();
        if (actions.setMcpConfig) actions.setMcpConfig(cfg);
        else cfg.save();
        if (actions.mcpState) mcpStatus->setText(actions.mcpState());
        keyHint->setText(tr("局域网和公网共用此密钥。请与分享链接分开发送。"));
        updateLinks();
        updateClients();
    };
    return widget;
}

#include "ui/settingsdialog.h"
#include "ui/pluginmanager.h"

#include <algorithm>

#include <QComboBox>

#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFile>
#include <QUrl>
#include <QLineEdit>
#include <QFileDialog>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QListWidget>
#include <QFormLayout>
#include <QSpinBox>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include "comm/updatechecker.h"
#include "data/language.h"
#include "ui/appearancedialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/shortcutdialog.h"
#include "ui/helptext.h"
#include "ui/smoothing.h"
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
        {tr("插件"), makePluginPage(actions)},
        {tr("更新"), makeUpdatePage(actions)},
        {tr("配置备份"), makeConfigPage(actions)},
        {tr("关于"), makeAboutPage()},
    };
    for (const auto &[title, widget] : pages) {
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
    okButton->setDefault(true);
    applyButton->setToolTip(tr("保存现在的设置，窗口不关"));
    auto applyAll = [this] {
        if (m_applyServer)
            m_applyServer();
        if (m_showHelp)
            HelpText::setShown(m_showHelp->isChecked());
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
                if (answer == QMessageBox::Yes) {
                    QTimer::singleShot(0, qApp, [] {
                        QStringList arguments = QCoreApplication::arguments();
                        arguments.removeFirst();
                        if (QProcess::startDetached(QCoreApplication::applicationFilePath(), arguments))
                            QCoreApplication::quit();
                    });
                }
            }
        }
        if (m_logFolder) {
            LogSettings::setFolder(m_logFolder->text().trimmed().isEmpty() ? LogSettings::defaultFolder()
                                                                           : m_logFolder->text().trimmed());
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
        auto *profiles = new QPushButton(tr("通道方案(设备代号)…"), widget);
        profiles->setToolTip(tr("按下位机发的「#ID 代号」记通道名、单位：选代号逐路填，换板子、切模式时自动换"));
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
        delayBox->addItem(ms == 0 ? tr("0(当场算)") : tr("%1 ms").arg(ms), ms);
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
    auto *recordCsv = new QCheckBox(tr("录制时同时存一份 CSV(解析后的通道数据，跟录制文件同名)"), widget);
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

    // 平滑的两个总开关(原来纵轴平滑在每个波形的右键菜单里，收到这里统一管)
    m_timelineSmooth = new QCheckBox(tr("时间轴平滑"), widget);
    m_timelineSmooth->setChecked(Smoothing::timeline());
    m_timelineSmooth->setToolTip(tr("拖时间轴滑块、点滑轨、在滑条上滚滚轮时，画面平滑地跟过去；关了就直接到位"));
    layout->insertWidget(layout->count() - 1, m_timelineSmooth);
    m_axisSmooth = new QCheckBox(tr("纵轴平滑"), widget);
    m_axisSmooth->setChecked(Smoothing::axis());
    m_axisSmooth->setToolTip(tr("波形图、频谱图的自动纵轴范围变了时，在零点几秒里滑过去；关了就一下跳过去"));
    layout->insertWidget(layout->count() - 1, m_axisSmooth);

    // 波形最高刷新率：屏幕 120 / 144 Hz、开着几个大波形图时，每次屏幕刷新都画很占主线程
    auto *fpsRow = new QHBoxLayout;
    fpsRow->addWidget(new QLabel(tr("波形刷新率"), widget));
    m_waveformFps = new QComboBox(widget);
    m_waveformFps->setObjectName(QStringLiteral("waveformMaxFps"));
    m_waveformFps->addItem(tr("跟屏幕一样"), 0);
    for (int fps : {120, 60, 30})
        m_waveformFps->addItem(tr("最高 %1 Hz").arg(fps), fps);
    const int currentFps = m_waveformFps->findData(Smoothing::waveformMaxFps());
    m_waveformFps->setCurrentIndex(currentFps >= 0 ? currentFps : 0);
    m_waveformFps->setToolTip(tr("波形图每秒最多画几次。屏幕是 120 / 144 Hz、开着几个大波形图时，每次屏幕刷新都画很占电脑，"
                                 "界面会一顿一顿；设成 60 Hz 能省一大半，滚动看着还是顺的。\n"
                                 "按屏幕刷新的整数分之一画，节奏均匀：144 Hz 的屏幕设 60 Hz 实际是 48 Hz"));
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
                              "想加别的语言：照着内置的英文翻译表写一份「语言代码.json」，放进 %1")
                               .arg(QDir::toNativeSeparators(Language::userFolder())));
    languageRow->addWidget(m_language);
    languageRow->addStretch(1);
    layout->insertLayout(layout->count() - 1, languageRow);
    return widget;
}

QWidget *SettingsDialog::makeLogPage()
{
    auto *widget = page(tr("日志"),
                        tr("日志都放在下面这个文件夹里，分三个子文件夹：「收发记录」是命令行里的收发、自动化日志和提示，"
                           "按天分文件；「流程报告」是每次流程跑完的记录(开始结束时间、每一步、结果)，产线追溯用；"
                           "「运行日志」是软件自己的诊断记录，一直记、只留最近 7 天，遇到问题时发给开发者。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    int at = layout->count() - 1;  // 插在最后的弹簧前面

    // 文件夹：可以直接改，也可以「选择…」；「打开」在访达 / 资源管理器里打开
    m_logFolder = new QLineEdit(LogSettings::folder(), widget);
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

    m_saveTraffic = new QCheckBox(tr("把收发记录存成文件"), widget);
    m_saveTraffic->setChecked(LogSettings::saveTraffic());
    m_saveTraffic->setToolTip(tr("命令行里收到的(←)、发出的(→)、自动化日志(⚙)、提示(•)，每行带日期时间，按天一个文件，"
                                 "一个文件超过 50 MB 另起一个。收到的文字显示不过来时也照记；二进制波形帧不记"));
    layout->insertWidget(at++, m_saveTraffic);
    m_saveReports = new QCheckBox(tr("每次流程跑完存一份运行报告"), widget);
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
                        tr("连着设备的同时，再连一条到自己的服务器：设备发来的数据传上去(原样转发，或者隔一段时间发一次各通道的最新值)，"
                           "异地也能看、能存档；勾上「允许服务器下发命令」后，服务器发来的东西当成命令发给设备。\n"
                           "要从服务器接收设备的数据(设备把数据发到服务器)，连接方式选 MQTT / WebSocket / TCP 客户端就行，不用在这里设。"),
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
    host->setPlaceholderText(tr("服务器地址，比如 broker.example.com 或 192.168.1.10"));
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
    upload->addItem(tr("原样转发设备发来的字节"), int(ServerBridge::Config::Upload::Raw));
    upload->addItem(tr("隔一段时间发一次各通道的最新值(JSON)"), int(ServerBridge::Config::Upload::Values));
    upload->addItem(tr("不上传(只收下发的命令)"), int(ServerBridge::Config::Upload::Off));
    upload->setCurrentIndex(qMax(0, upload->findData(int(config.upload))));
    upload->setToolTip(tr("最新值的格式：{\"time\": \"2026-11-21T10:00:00.123\", \"frame\": 1234, \"values\": {\"Speed\": 1500, …}}，一条一行"));
    auto *interval = new QSpinBox(widget);
    interval->setRange(20, 60000);
    interval->setSuffix(tr(" ms"));
    interval->setValue(config.intervalMs);
    interval->setToolTip(tr("原样转发：攒这么久发一次(MQTT 一次一条消息)；最新值：隔这么久发一次"));
    auto *allowCommands = new QCheckBox(tr("允许服务器下发命令(发来的东西原样发给设备，命令行里会记一笔)"), widget);
    allowCommands->setChecked(config.allowCommands);
    form->addRow(tr("协议"), kind);
    form->addRow(tr("地址"), host);
    form->addRow(tr("端口"), port);
    form->addRow(tr("WebSocket 地址"), url);
    form->addRow(tr("用户名"), username);
    form->addRow(tr("密码"), password);
    form->addRow(tr("客户端 ID"), clientId);
    form->addRow(tr("上传到主题"), uploadTopic);
    form->addRow(tr("命令主题"), commandTopic);
    form->addRow(tr("上传什么"), upload);
    form->addRow(tr("间隔"), interval);
    form->addRow(QString(), allowCommands);
    layout->insertLayout(at++, form);
    auto *state = new QLabel(widget);
    state->setProperty("role", "hint");
    state->setWordWrap(true);
    layout->insertWidget(at++, state);
    auto refreshState = [state, actions] {
        state->setText(tr("现在：%1").arg(actions.serverState ? actions.serverState() : QString()));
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
                        tr("别的开发者用插件 SDK 写的控件，编译好的动态库(Windows .dll、macOS .dylib)放进插件文件夹，"
                           "重启后出现在「更多控件…」的「插件」分类里。插件要跟上位机用同一个 Qt 版本和编译器编译。\n"
                           "插件能读通道数据、能给设备发命令：只装信任的插件。"),
                        m_pages);
    auto *layout = qobject_cast<QVBoxLayout *>(widget->layout());
    int at = layout->count() - 1;
    const QString folder = PluginManager::defaultFolders().value(0);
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
    auto *loadedLabel = new QLabel(loaded.isEmpty() ? tr("还没有加载插件") : tr("已加载：\n%1").arg(loaded.join(QLatin1Char('\n'))),
                                   widget);
    loadedLabel->setWordWrap(true);
    loadedLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->insertWidget(at++, loadedLabel);
    if (!errors.isEmpty()) {
        auto *errorLabel = new QLabel(tr("加载不了：\n%1").arg(errors.join(QLatin1Char('\n'))), widget);
        errorLabel->setProperty("role", "hint");
        errorLabel->setProperty("error", true);
        errorLabel->setWordWrap(true);
        errorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->insertWidget(at++, errorLabel);
    }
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

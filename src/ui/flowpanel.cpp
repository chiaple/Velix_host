#include "ui/flowpanel.h"

#include "automation/variables.h"
#include "ui/elidedlabel.h"

#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QAbstractItemView>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QRegularExpression>
#include <QCheckBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <memory>

#include "automation/automationstore.h"
#include "automation/describe.h"
#include "automation/profilestore.h"
#include "data/filestore.h"
#include "ui/flowdialog.h"
#include "ui/glowfader.h"
#include "ui/ruledialog.h"
#include "ui/switchview.h"
#include "ui/logviewerdialog.h"
#include "ui/theme.h"
#include "ui/variablebutton.h"
#include "ui/helptext.h"

using Automation::AutomationStore;
using Automation::Flow;
using Automation::ProfileStore;
using Automation::Rule;

namespace {

constexpr int kBriefSteps = 4;  // 流程卡片的步骤摘要最多写几步，再多写「… 共 N 步」

// 列表里的小标题：「流程」「触发规则」
QLabel *sectionTitle(const QString &text)
{
    auto *label = new QLabel(text);
    label->setProperty("role", "sectionTitle");
    return label;
}

// 小标题 + 右边的「＋」：「流程 ＋」「触发规则 ＋」「变量 ＋」，在哪一类下面加东西一目了然
QWidget *sectionHeader(const QString &text, const QString &addTip, const std::function<void()> &add)
{
    auto *header = new QWidget;
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->addWidget(sectionTitle(text));
    layout->addStretch();
    auto *button = new QToolButton(header);
    button->setObjectName(QStringLiteral("sectionAdd"));
    button->setText(QStringLiteral("＋"));
    button->setToolTip(addTip);
    button->setAutoRaise(true);
    QObject::connect(button, &QToolButton::clicked, header, add);
    layout->addWidget(button);
    return header;
}

// 把 JSON 解析出错的位置(第几个字符)换成"第几行第几列"，手改配置时好找
QString jsonErrorText(const QString &text, const QJsonParseError &error)
{
    const QByteArray utf8 = text.toUtf8();
    const QByteArray before = utf8.left(error.offset);
    const int line = before.count('\n') + 1;
    const int column = QString::fromUtf8(before.mid(before.lastIndexOf('\n') + 1)).size() + 1;
    return QObject::tr("JSON 格式不对(第 %1 行第 %2 列)：%3").arg(line).arg(column).arg(error.errorString());
}

// 去掉整行以 // 开头的注释行(前面可以有空格)。只认整行的，免得把字符串里的 "http://" 当成注释。
// 换成空行而不是删掉：JSON 出错时报的"第几行"还对得上编辑框里的行号
QString stripCommentLines(const QString &text)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        if (line.trimmed().startsWith(QLatin1String("//")))
            line.clear();
    }
    return lines.join(QLatin1Char('\n'));
}

// 打包在程序里的文档(CMakeLists.txt 的 qt_add_resources "docs")
QString docText(const QString &name)
{
    QFile file(QStringLiteral(":/docs/") + name);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll())
                                          : QObject::tr("(说明没打包进程序，见 docs/%1)").arg(name);
}

// 格式说明：中文版，给人看(「格式说明」窗口)
QString referenceText()
{
    return docText(QStringLiteral("automation-json-reference.md"));
}

// 给 AI 的版本：英文的执行规则 + JSON Schema(字段、类型、取值的精确定义，没有歧义)。
// Schema 压成一行再给：去掉缩进空格，AI 照样读，省一半长度。复制给 AI、空方案的「编辑 JSON」用
QString aiSpecText()
{
    const QJsonDocument schema = QJsonDocument::fromJson(docText(QStringLiteral("automation.schema.json")).toUtf8());
    return docText(QStringLiteral("automation-ai-spec.md"))
           + QStringLiteral("\n## JSON Schema (draft 2020-12)\n\n```json\n%1\n```\n")
                 .arg(QString::fromUtf8(schema.toJson(QJsonDocument::Compact)));
}

// 格式说明每行前面加 // 变成注释。
// 新建的空方案打开「编辑 JSON」时放在最上面：整个编辑框复制给 AI，说明和配置就一起带过去了
QString commentedReference()
{
    QStringList lines{QObject::tr("// ===== 给 AI 的格式说明(英文精简版；中文说明点「格式说明」看)。// 开头的行都是注释，保存时会忽略 ====="),
                      QObject::tr("// 用法：把整个编辑框全选复制给 AI，在最后写上需求；AI 生成的 JSON 再整个贴回来"),
                      QStringLiteral("//")};
    for (const QString &line : aiSpecText().split(QLatin1Char('\n')))
        lines.append(line.isEmpty() ? QStringLiteral("//") : QStringLiteral("// ") + line);
    lines.append(QObject::tr("// ===== 说明到这里结束，下面是这个方案现在的配置 ====="));
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

// 排版 JSON 给人改。QJsonDocument::toJson 会把键按字母排，"type" 跑到每一步的最后，不好读；
// 这里把编号、名字、类型这几个放最前面，其余的照字母顺序
QString prettyJson(const QJsonValue &value, int indent = 0)
{
    const QString pad(indent * 2, ' ');
    const QString inner((indent + 1) * 2, ' ');
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.isEmpty())
            return QStringLiteral("{}");
        static const QStringList kFirst = {"id", "name", "type", "manualSend"};
        QStringList keys;
        for (const QString &key : kFirst) {
            if (object.contains(key))
                keys.append(key);
        }
        for (const QString &key : object.keys()) {
            if (!kFirst.contains(key))
                keys.append(key);
        }
        QStringList parts;
        for (const QString &key : std::as_const(keys))
            parts.append(inner + prettyJson(key) + QStringLiteral(": ") + prettyJson(object.value(key), indent + 1));
        return QStringLiteral("{\n") + parts.join(QStringLiteral(",\n")) + QStringLiteral("\n") + pad + QStringLiteral("}");
    }
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        if (array.isEmpty())
            return QStringLiteral("[]");
        QStringList parts;
        for (const QJsonValue &item : array)
            parts.append(inner + prettyJson(item, indent + 1));
        return QStringLiteral("[\n") + parts.join(QStringLiteral(",\n")) + QStringLiteral("\n") + pad + QStringLiteral("]");
    }
    // 字符串、数字、true/false：借 QJsonDocument 转义(引号、换行这些)，包成一个元素的数组再去掉两边的 [ ]
    const QByteArray compact = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(compact.mid(1, compact.size() - 2));
}

} // namespace

FlowPanel::FlowPanel(AutomationStore *store, ProfileStore *profiles, const CommandStore *commands, FileStore *files,
                     QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_profiles(profiles)
    , m_commands(commands)
    , m_files(files)
    , m_stateLabel(new QLabel(this))
    , m_pathLabel(new QLabel(this))
    , m_resultLabel(new QLabel(this))
    , m_stopButton(new QPushButton(tr("停止"), this))
    , m_rows(new QVBoxLayout)
    , m_scroll(new QScrollArea(this))
    , m_empty(new QWidget(this))
    , m_createRow(new QWidget(this))
    , m_settings(new QWidget(this))
    , m_manualSend(new QComboBox(this))
    , m_onConnectFlow(new QComboBox(this))
    , m_onConnectDelay(new QSpinBox(this))
    , m_profileBox(new QComboBox(this))
{
    // ---- 方案：下拉框切换，「管理」菜单新建 / 改名 / 删除 / 导入 / 导出 ----
    m_profileBox->setToolTip(tr("方案 = 一套流程、规则和文件区。\n"
                                "只有当前方案的规则会自动触发，别的方案互不干扰"));
    m_profileBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_profileBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);  // 方案名长了也不撑宽
    m_profileBox->setMinimumContentsLength(6);
    // activated 只在用户自己选的时候发；程序里 setCurrentIndex 不发，免得重填下拉框时又切一次
    connect(m_profileBox, &QComboBox::activated, this, &FlowPanel::switchProfile);

    auto *manageButton = new QPushButton(tr("管理"), this);
    manageButton->setToolTip(tr("新建、改名、删除方案，导入或导出方案文件"));
    auto *manageMenu = new QMenu(manageButton);
    connect(manageMenu->addAction(tr("新建方案…")), &QAction::triggered, this, &FlowPanel::newProfile);
    connect(manageMenu->addAction(tr("重命名…")), &QAction::triggered, this, &FlowPanel::renameProfile);
    connect(manageMenu->addAction(tr("删除这个方案…")), &QAction::triggered, this, &FlowPanel::removeProfile);
    manageMenu->addSeparator();
    connect(manageMenu->addAction(tr("导入…")), &QAction::triggered, this, &FlowPanel::importProfile);
    connect(manageMenu->addAction(tr("导出这个方案…")), &QAction::triggered, this, &FlowPanel::exportProfile);
    manageMenu->addSeparator();
    // 流程、规则、变量都写在一份 JSON 里：整份改(或者贴 AI 写好的)从这里进
    QAction *editJsonAction = manageMenu->addAction(tr("编辑 JSON…"));
    editJsonAction->setToolTip(tr("流程和规则都写在一份 JSON 里，写法见「格式说明」"));
    connect(editJsonAction, &QAction::triggered, this, &FlowPanel::editJson);
    connect(manageMenu->addAction(tr("格式说明(可复制给 AI)…")), &QAction::triggered, this, [this] { showReference(this); });
    manageMenu->addSeparator();
    connect(manageMenu->addAction(tr("查看流程报告…")), &QAction::triggered, this,
            [this] { LogViewerDialog::open(this, LogViewerDialog::Kind::FlowReports); });
    manageButton->setMenu(manageMenu);

    auto *profileRow = new QHBoxLayout;
    profileRow->addWidget(new QLabel(tr("方案"), this));
    profileRow->addWidget(m_profileBox, 1);
    profileRow->addWidget(manageButton);

    // ---- 状态卡片 ----
    // 只在运行中、或者有上次结果时显示；空闲时只留结果那一行
    auto *status = new QFrame(this);
    m_status = status;
    status->setProperty("role", "flowStatus");

    m_stateLabel->setProperty("role", "flowState");
    m_pathLabel->setProperty("role", "commandContent");
    m_pathLabel->setWordWrap(true);
    m_resultLabel->setProperty("role", "flowResult");
    m_resultLabel->setWordWrap(true);
    m_resultLabel->hide();  // 还没跑过就不显示

    m_stopButton->setObjectName(QStringLiteral("stopFlowButton"));  // 红色边框：危险操作
    m_stopButton->setProperty("size", "small");
    m_stopButton->setToolTip(tr("取消正在进行的等待，整个流程按「已取消」结束"));
    connect(m_stopButton, &QPushButton::clicked, this, &FlowPanel::stopRequested);

    // 运行监视：在等什么、等了多久 / 最多等多久、第几次重试、这次一共跑了多久，运行中每 0.2 秒刷新
    m_monitorLabel = new QLabel(status);
    m_monitorLabel->setObjectName(QStringLiteral("flowMonitor"));
    m_monitorLabel->setProperty("role", "hint");
    m_monitorLabel->setWordWrap(true);
    m_monitorLabel->hide();
    m_monitorTimer = new QTimer(this);
    m_monitorTimer->setInterval(200);
    connect(m_monitorTimer, &QTimer::timeout, this, [this] {
        const QString text = m_monitorSource ? m_monitorSource() : QString();
        m_monitorLabel->setText(text);
        m_monitorLabel->setVisible(m_running && !text.isEmpty());
    });

    // 失败后：「从第 N 步重跑」(前面做过的不再做)，旁边的箭头可以选从别的步开始
    m_resumeButton = new QToolButton(status);
    m_resumeButton->setObjectName(QStringLiteral("resumeFlowButton"));
    m_resumeButton->setProperty("size", "small");
    m_resumeButton->setPopupMode(QToolButton::MenuButtonPopup);
    m_resumeButton->setMenu(new QMenu(m_resumeButton));
    m_resumeButton->hide();
    connect(m_resumeButton, &QToolButton::clicked, this, [this] {
        if (m_failedStep >= 0)
            emit resumeRequested(m_failedFlow, m_failedStep);
    });

    auto *statusLayout = new QGridLayout(status);
    statusLayout->setContentsMargins(10, 8, 8, 8);
    statusLayout->setVerticalSpacing(4);
    statusLayout->addWidget(m_stateLabel, 0, 0);
    statusLayout->addWidget(m_stopButton, 0, 1, Qt::AlignRight);
    statusLayout->addWidget(m_pathLabel, 1, 0, 1, 2);
    statusLayout->addWidget(m_monitorLabel, 2, 0, 1, 2);
    statusLayout->addWidget(m_resultLabel, 3, 0, 1, 2);
    statusLayout->addWidget(m_resumeButton, 4, 0, 1, 2, Qt::AlignLeft);

    // ---- 流程、规则列表(多了能上下滚) ----
    auto *list = new QWidget;
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(8);
    auto *listLayout = new QVBoxLayout(list);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(8);
    listLayout->addLayout(m_rows);       // 变量、流程、规则(配置一变整个重做)
    listLayout->addWidget(m_settings);   // 运行设置(一直在，不重做)
    listLayout->addStretch();
    m_scroll->setWidget(list);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    // ---- 还没有配置时：说明 + 「加入示例」 ----
    auto *emptyHint = new QLabel(m_empty);
    emptyHint->setObjectName(QStringLiteral("emptyHint"));
    emptyHint->setProperty("role", "hint");
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyHint->setWordWrap(true);
    auto *exampleButton = new QPushButton(tr("加入示例"), m_empty);
    exampleButton->setObjectName(QStringLiteral("exampleButton"));
    exampleButton->setToolTip(tr("加入一份握手测试的示例，连接方式选「测试数据」连上就能直接运行"));
    connect(exampleButton, &QPushButton::clicked, this, &FlowPanel::loadExample);
    auto *emptyLayout = new QVBoxLayout(m_empty);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    // 配置读不进来时：直接给个「编辑 JSON」改它(平时在「管理」菜单里)
    auto *emptyJson = new QPushButton(tr("编辑 JSON"), m_empty);
    emptyJson->setObjectName(QStringLiteral("emptyJsonButton"));
    connect(emptyJson, &QPushButton::clicked, this, &FlowPanel::editJson);
    auto *emptyButtons = new QHBoxLayout;
    emptyButtons->addWidget(m_createRow, 1);
    emptyButtons->addWidget(exampleButton, 1);
    emptyButtons->addWidget(emptyJson, 1);
    emptyLayout->addWidget(emptyHint, 1);
    emptyLayout->addLayout(emptyButtons);

    // ---- 空的时候的「＋ 新建流程」(有内容以后，新建按钮在各小标题右边) ----
    auto *newFlow = new QPushButton(tr("＋ 新建流程"), m_createRow);
    newFlow->setToolTip(tr("一步步添加：发送、等待、判断、调用子流程……"));
    connect(newFlow, &QPushButton::clicked, this, [this] { editFlow(QString()); });
    auto *createLayout = new QHBoxLayout(m_createRow);
    createLayout->setContentsMargins(0, 0, 0, 0);
    createLayout->addWidget(newFlow);

    // ---- 最下面：手动发送的处理方式、编辑 JSON ----
    m_manualSend->addItem(tr("先提示"), int(AutomationStore::ManualSend::Ask));
    m_manualSend->addItem(tr("直接发送"), int(AutomationStore::ManualSend::Allow));
    m_manualSend->setToolTip(tr("流程运行时，在终端、指令、按钮上手动发送：\n"
                                "先提示 —— 弹窗确认了才发，免得打乱流程\n"
                                "直接发送 —— 不问，照常发"));
    connect(m_manualSend, &QComboBox::currentIndexChanged, this, [this] {
        m_store->setManualSend(AutomationStore::ManualSend(m_manualSend->currentData().toInt()));
    });

    // 连接后自动运行：连上下位机就跑一个流程(握手、下发配置、开始应答……)，不用等设备先打印什么
    m_onConnectFlow->setObjectName(QStringLiteral("onConnectFlow"));
    // 宽度按「最少显示几个字」算，不按最长的流程名撑开：名字长了会把整个自动化页撑得比侧边栏宽
    m_onConnectFlow->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_onConnectFlow->setMinimumContentsLength(6);
    m_onConnectFlow->setToolTip(tr("连上下位机后自动运行这个流程(串口、网络这些真连接；CSV 文件和录制回放不运行)。\n"
                                   "每次连接都会运行一次"));
    m_onConnectDelay->setRange(0, 600000);
    m_onConnectDelay->setSingleStep(100);
    m_onConnectDelay->setSuffix(QStringLiteral(" ms"));
    m_onConnectDelay->setSpecialValueText(tr("马上"));
    m_onConnectDelay->setToolTip(tr("连上后等多久再运行：设备上电还在打印启动信息时，等它打完"));
    auto applyOnConnect = [this] {
        m_store->setOnConnect(m_onConnectFlow->currentData().toString(), m_onConnectDelay->value());
    };
    connect(m_onConnectFlow, &QComboBox::currentIndexChanged, this, applyOnConnect);
    connect(m_onConnectDelay, &QSpinBox::valueChanged, this, applyOnConnect);
    // 选了「不自动运行」就用不到延时：藏起来
    m_onConnectDelay->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *onConnect = new QHBoxLayout;
    onConnect->setSpacing(6);
    onConnect->addWidget(m_onConnectFlow, 1);
    onConnect->addWidget(m_onConnectDelay);

    // ---- 列表最后：运行设置(一张卡片，跟流程、规则一起滚) ----
    auto *settingsCard = new QFrame(m_settings);
    settingsCard->setProperty("role", "commandRow");
    auto *settingsForm = new QFormLayout(settingsCard);
    settingsForm->setContentsMargins(10, 8, 10, 8);
    settingsForm->setRowWrapPolicy(QFormLayout::WrapLongRows);  // 侧边栏窄：放不下就把下拉框换到标签下面
    settingsForm->addRow(tr("连接后自动运行"), onConnect);
    settingsForm->addRow(tr("运行时手动发送"), m_manualSend);
    auto *settingsLayout = new QVBoxLayout(m_settings);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(8);
    settingsLayout->addWidget(sectionTitle(tr("运行设置")));
    settingsLayout->addWidget(settingsCard);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addLayout(profileRow);
    layout->addWidget(status);
    layout->addWidget(m_empty, 1);
    layout->addWidget(m_scroll, 1);

    m_runGlow = new GlowFader(this);
    connect(m_runGlow, &GlowFader::changed, this, &FlowPanel::paintRunningCard);

    connect(m_store, &AutomationStore::changed, this, &FlowPanel::rebuild);
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, &FlowPanel::rebuild);
    // 保留的变量被流程改了：只改那一格，不重建整个列表(流程可能一秒改好几次)；正在编辑那一格时不打断
    connect(m_store, &AutomationStore::keptValueChanged, this, [this](const QString &name, const QString &value) {
        for (QLineEdit *edit : findChildren<QLineEdit *>()) {
            if (edit->property("variableName").toString() == name && !edit->hasFocus()) {
                const QSignalBlocker blocker(edit);
                edit->setText(value);
            }
        }
    });
    if (m_files)  // 文件区加了、改名了文件：变量的下拉框跟着更新
        connect(m_files, &FileStore::changed, this, &FlowPanel::rebuild);
    connect(m_profiles, &ProfileStore::changed, this, &FlowPanel::rebuildProfiles);
    rebuild();
    rebuildProfiles();
    setRunState(false, QString());
}

void FlowPanel::setRunState(bool running, const QString &path, const QString &flowId)
{
    m_running = running;
    if (!running)
        m_runningFlowId.clear();
    else if (!flowId.isEmpty())
        m_runningFlowId = flowId;
    updateRunningCard();
    m_stateLabel->setText(running ? tr("● 运行中") : tr("● 空闲"));
    m_stateLabel->setProperty("running", running);
    Theme::repolish(m_stateLabel);  // 样式表按 running 属性换颜色
    m_pathLabel->setText(running ? path : tr("在下面点「运行」，或者等规则触发"));
    m_stopButton->setVisible(running);
    for (QPushButton *button : std::as_const(m_runButtons))
        button->setEnabled(!running);
    if (running) {
        m_monitorTimer->start();
    } else {
        m_monitorTimer->stop();
        m_monitorLabel->hide();
    }
    updateResumeButton();
    // 空闲时只留上次的结果：状态和「在下面点运行」都不显示；还没跑过就整张卡片不显示
    m_stateLabel->setVisible(running);
    m_pathLabel->setVisible(running);
    m_status->setVisible(running || m_hasResult);
}

void FlowPanel::setFailedStep(const QString &flowId, int step)
{
    m_failedFlow = flowId;
    m_failedStep = step;
    updateResumeButton();
}

void FlowPanel::updateResumeButton()
{
    const Flow *flow = m_failedStep >= 0 ? m_store->findFlow(m_failedFlow) : nullptr;
    const bool shown = !m_running && flow && size_t(m_failedStep) < flow->steps.size();
    m_resumeButton->setVisible(shown);
    if (!shown)
        return;
    m_resumeButton->setText(tr("从第 %1 步重跑").arg(m_failedStep + 1));
    m_resumeButton->setToolTip(tr("从失败的那一步接着跑，前面做过的步骤跳过(变量从初值开始，前面存的不会有)。\n"
                                  "点旁边的箭头选从别的步开始"));
    QMenu *menu = m_resumeButton->menu();
    menu->clear();
    const QString flowId = m_failedFlow;
    for (size_t i = 0; i < flow->steps.size(); ++i) {
        QString text = tr("从第 %1 步：%2").arg(i + 1).arg(describeStep(flow->steps[i], m_commands));
        if (int(i) == m_failedStep)
            text += tr("  ← 失败在这里");
        menu->addAction(text, this, [this, flowId, i] { emit resumeRequested(flowId, int(i)); });
    }
}

void FlowPanel::setLastResult(const QString &text, bool success)
{
    m_resultLabel->setText(tr("上次：%1").arg(text));
    m_resultLabel->setProperty("success", success);
    Theme::repolish(m_resultLabel);
    m_resultLabel->show();
    m_hasResult = true;
    m_status->setVisible(true);
}

namespace {

// 正在运行的流程卡片上那圈会呼吸的边框：盖在卡片上的透明小控件，只画一圈圆角边框，不接收鼠标，
// 跟着卡片改大小。每帧只重画这一圈；原来每帧给卡片设一次样式表，卡片里的按钮、文字都要跟着重新套样式
class GlowBorder : public QWidget
{
public:
    explicit GlowBorder(QWidget *card)
        : QWidget(card)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        card->installEventFilter(this);
        setGeometry(card->rect());
        raise();
        show();
    }

    void setColor(const QColor &color)
    {
        if (color == m_color)
            return;
        m_color = color;
        update();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parent() && event->type() == QEvent::Resize)
            setGeometry(parentWidget()->rect());
        return false;
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(m_color, 1.0));
        painter.setBrush(Qt::NoBrush);
        // 跟 theme.qss 里卡片(commandRow)的边框重合：1 像素、圆角 8
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
    }

private:
    QColor m_color;
};

}  // namespace

void FlowPanel::updateRunningCard()
{
    QFrame *card = m_flowCards.value(m_runningFlowId);
    if (card && card != m_glowCard) {
        delete m_glowBorder;  // 换了一个流程在跑：原来那张直接恢复
        m_glowCard = card;
    }
    if (card)
        m_runGlow->setTarget(Theme::color(QStringLiteral("accent")), true);
    else
        m_runGlow->setTarget(QColor(), false);  // 停了：慢慢熄灭(m_glowCard 还指着原来那张)
    paintRunningCard();
}

void FlowPanel::paintRunningCard()
{
    if (!m_glowCard || !m_runGlow->isOn()) {
        delete m_glowBorder;  // 熄灭了：只剩样式表里的普通边框(QPointer 已经空了也没关系)
        return;
    }
    if (!m_glowBorder)
        m_glowBorder = new GlowBorder(m_glowCard);
    // 强调色按亮度(开灯程度 × 呼吸)叠在卡片平时的边框上
    QColor color = m_runGlow->color();
    color.setAlphaF(float(m_runGlow->brightness()));
    static_cast<GlowBorder *>(m_glowBorder.data())->setColor(color);
}

// 跟指令列表一样，配置一变就整个重做，规则、流程一般就几条
void FlowPanel::rebuild()
{
    while (m_rows->count() > 0) {
        QLayoutItem *item = m_rows->takeAt(0);
        if (QWidget *widget = item->widget()) {
            widget->hide();
            widget->deleteLater();  // 点的是某一行里的按钮时，这一行还在执行代码，不能立刻删
        }
        delete item;
    }
    m_runButtons.clear();
    m_flowCards.clear();

    const Automation::Variables &variables = m_store->variables();
    const bool empty = variables.isEmpty() && m_store->flows().isEmpty() && m_store->rules().isEmpty();
    // 有内容时三个小标题都在(哪怕这一类还没有)，新建按钮「＋」在各自小标题右边
    if (!empty && !m_store->hasUnparsed()) {
        m_rows->addWidget(sectionHeader(tr("流程"), tr("新建流程：一步步添加发送、等待、判断、调用子流程……"),
                                        [this] { editFlow(QString()); }));
        for (int i = 0; i < m_store->flows().size(); ++i)
            m_rows->addWidget(createFlowRow(i));
        m_rows->addWidget(sectionHeader(tr("触发规则"), tr("新建规则：设备发来的某一行满足条件时，自动启动一个流程"),
                                        [this] { editRule(QString()); }));
        for (int i = 0; i < m_store->rules().size(); ++i)
            m_rows->addWidget(createRuleRow(i));
        m_rows->addWidget(sectionHeader(tr("变量"),
                                        tr("新建变量：几个地方要用同一个值(比如目标 CRC)时，定义成变量；"
                                           "编辑步骤、规则时点「变量」插入。\n"
                                           "改一下变量，用到它的地方全跟着变。也可以绑定文件区的文件，「传输文件」里直接选它"),
                                        [this] { newVariable(); }));
        for (auto it = variables.cbegin(); it != variables.cend(); ++it)
            m_rows->addWidget(createVariableRow(it.key(), it.value()));  // 按什么找在里面问 m_store
    }

    m_scroll->setVisible(!empty);
    m_empty->setVisible(empty);
    // 配置文件读不进来时也是空的，但这时不能让人点「加入示例」把原来那份盖掉
    auto *hint = m_empty->findChild<QLabel *>(QStringLiteral("emptyHint"));
    hint->setText(m_store->hasUnparsed()
                      ? tr("保存的流程配置读不进来\n\n原因写在终端里。点下面的「编辑 JSON」改好以后才能用，"
                           "改好之前那份配置原样保留")
                      : tr("还没有流程\n\n流程是一串步骤：发命令、等回复、判断……\n"
                           "规则在设备的回复满足条件时自动启动流程。\n\n"
                           "点「＋ 新建流程」一步步添加，或者先加入示例看看"));
    m_empty->findChild<QPushButton *>(QStringLiteral("emptyJsonButton"))->setVisible(m_store->hasUnparsed());
    hint->setVisible(m_store->hasUnparsed() || HelpText::shown());  // 读不进来是报错，一直显示
    m_empty->findChild<QPushButton *>(QStringLiteral("exampleButton"))->setVisible(!m_store->hasUnparsed());
    m_createRow->setVisible(!m_store->hasUnparsed());

    {
        // QSignalBlocker：这一段里下拉框不发信号，免得"按配置设下拉框"又反过来改一遍配置
        const QSignalBlocker blocker(m_manualSend);
        m_manualSend->setCurrentIndex(m_manualSend->findData(int(m_store->manualSend())));
    }
    {
        const QSignalBlocker flowBlocker(m_onConnectFlow);
        const QSignalBlocker delayBlocker(m_onConnectDelay);
        m_onConnectFlow->clear();
        m_onConnectFlow->addItem(tr("不自动运行"), QString());
        for (const Flow &flow : m_store->flows())
            m_onConnectFlow->addItem(flow.name, flow.id);
        m_onConnectFlow->setCurrentIndex(qMax(0, m_onConnectFlow->findData(m_store->onConnectFlow())));
        m_onConnectDelay->setValue(m_store->onConnectDelayMs());
        m_onConnectDelay->setVisible(!m_store->onConnectFlow().isEmpty());  // 不自动运行就用不到延时
        m_onConnectFlow->setEnabled(!m_store->hasUnparsed());
    }
    setRunState(m_running, m_pathLabel->text());  // 里面会按新建的卡片重新挂上运行中的发光
}

// 一行：
//   握手测试                 [运行] ⚙ ✕
//   发送 PING → 等待 → 判断
QWidget *FlowPanel::createFlowRow(int index)
{
    const Flow &flow = m_store->flows().at(index);
    const QString id = flow.id;

    auto *row = new QFrame;
    row->setProperty("role", "commandRow");  // 跟指令列表同一种小卡片
    m_flowCards.insert(flow.id, row);

    auto *name = new QLabel(flow.name, row);
    name->setProperty("role", "commandName");
    name->setWordWrap(true);  // 名字长就折行，不把侧边栏撑宽
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    // 第二行：步骤摘要「发送 PING → 等待 → 判断 … 共 6 步」，一眼看出这个流程干什么；
    // 每一步的详细内容放悬停提示里
    QStringList brief;
    QStringList full;
    const int stepCount = int(flow.steps.size());
    for (int i = 0; i < stepCount; ++i) {
        const Automation::Step &step = flow.steps.at(size_t(i));
        const QString title = Automation::stepTypeTitle(step.type);
        const QString content = Automation::describeStep(step, m_commands, &m_store->flows(), m_files);
        full.append(tr("%1. %2  %3").arg(i + 1).arg(title, content));
        if (i >= kBriefSteps)
            continue;
        // 发送的内容短，写出来最有用(发的是哪条命令)；别的步骤只写类型
        if (step.type == Automation::Step::Type::Send && !content.isEmpty()) {
            const QString what = content.section(QStringLiteral("  "), 0, 0);  // 去掉后面标的行尾 \r\n
            brief.append(tr("%1 %2").arg(title, what.size() > 12 ? what.left(11) + QStringLiteral("…") : what));
        }
        else
            brief.append(title);
    }
    QString summary = stepCount == 0 ? tr("还没有步骤") : brief.join(QStringLiteral(" → "));
    if (stepCount > kBriefSteps)
        summary += tr(" … 共 %1 步").arg(stepCount);
    auto *detail = new QLabel(summary, row);
    detail->setProperty("role", "commandContent");
    detail->setTextFormat(Qt::PlainText);
    detail->setWordWrap(true);
    detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    full.prepend(tr("编号 %1(JSON 里用)").arg(flow.id));
    detail->setToolTip(full.join(QLatin1Char('\n')));

    auto *run = new QPushButton(tr("运行"), row);
    run->setProperty("size", "small");
    connect(run, &QPushButton::clicked, this, [this, id] { emit runRequested(id); });
    m_runButtons.append(run);

    auto *edit = new QToolButton(row);
    edit->setText(QStringLiteral("⚙"));
    edit->setToolTip(tr("修改"));
    connect(edit, &QToolButton::clicked, this, [this, id] { editFlow(id); });
    auto *remove = new QToolButton(row);
    remove->setObjectName(QStringLiteral("closeButton"));
    remove->setText(QStringLiteral("✕"));
    remove->setToolTip(tr("删除"));
    connect(remove, &QToolButton::clicked, this, [this, id] { removeFlow(id); });

    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(10, 8, 6, 8);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    grid->addWidget(name, 0, 0);
    grid->setColumnStretch(0, 1);
    grid->addWidget(run, 0, 1);
    grid->addWidget(edit, 0, 2);
    grid->addWidget(remove, 0, 3);
    grid->addWidget(detail, 1, 0, 1, 4);
    return row;
}

// 一行：
//   测试数据运行到第 5 秒时…   [已启用] ⚙ ✕
//   正则 已运行 (\d+) 秒 >= "5" → 启动「握手测试」
QWidget *FlowPanel::createRuleRow(int index)
{
    const Rule &rule = m_store->rules().at(index);
    const QString id = rule.id;
    const Flow *target = m_store->findFlow(rule.startFlow);

    auto *row = new QFrame;
    row->setProperty("role", "commandRow");

    auto *name = new QLabel(rule.name, row);
    name->setProperty("role", "commandName");
    name->setWordWrap(true);
    // Ignored：不按最长的那个词要宽度(没有空格的英文名、正则折不开)，侧边栏多宽就在多宽里折行
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    const QString flowName = target ? target->name : rule.startFlow;
    // 卡片上写人话(「已运行 N 秒」里的 N ≥ 5)，精确的写法(正则原文)放悬停提示里
    auto describe = [&rule, &flowName](const QString &check) {
        return rule.delayMs > 0 ? tr("%1 → %2 ms 后启动「%3」").arg(check).arg(rule.delayMs).arg(flowName)
                                : tr("%1 → 启动「%2」").arg(check, flowName);
    };
    // 别的来源(字节、定时、断开)没有取值和条件，写它自己是什么
    QString sourceText;
    switch (rule.source) {
    case Automation::Rule::Source::Bytes: sourceText = tr("收到字节 %1").arg(rule.bytes); break;
    case Automation::Rule::Source::Timer: sourceText = tr("每 %1 秒").arg(double(rule.intervalMs) / 1000.0); break;
    case Automation::Rule::Source::Disconnect: sourceText = tr("设备断开时"); break;
    case Automation::Rule::Source::Line: break;
    }
    const QString detailText = describe(sourceText.isEmpty() ? Automation::describeCheckPlain(rule.extract, rule.condition) : sourceText);
    const QString exactText = describe(sourceText.isEmpty() ? Automation::describeCheck(rule.extract, rule.condition) : sourceText);
    // 条件里的 ${变量} 显示成变量名加现在的值
    auto *detail = new QLabel(variablesRichText(detailText, m_store->variables()), row);
    detail->setTextFormat(Qt::RichText);
    detail->setProperty("role", "commandContent");
    detail->setToolTip(exactText);
    detail->setWordWrap(true);  // 条件、延时、要启动的流程都写在这一行，侧边栏窄，折行显示全
    detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    // 启用开关：拨到右边(蓝色)是启用。停用的规则名字变灰
    auto *toggle = new SwitchView(row);
    toggle->setObjectName(QStringLiteral("ruleSwitch"));
    toggle->setFixedSize(34, 20);
    toggle->setOn(rule.enabled);
    toggle->setToolTip(rule.enabled ? tr("已启用：条件满足时自动启动流程。点一下停用")
                                    : tr("已停用：不会自动启动流程。点一下启用"));
    name->setProperty("off", !rule.enabled);
    connect(toggle, &QAbstractButton::clicked, this, [this, id, toggle] {
        toggle->setOn(!toggle->isOn());
        // 改配置会重建整个列表：等圆钮滑完再改，不然动画看不到
        const bool on = toggle->isOn();
        QTimer::singleShot(150, this, [this, id, on] { m_store->setRuleEnabled(id, on); });
    });

    auto *edit = new QToolButton(row);
    edit->setText(QStringLiteral("⚙"));
    edit->setToolTip(tr("修改"));
    connect(edit, &QToolButton::clicked, this, [this, id] { editRule(id); });
    auto *remove = new QToolButton(row);
    remove->setObjectName(QStringLiteral("closeButton"));
    remove->setText(QStringLiteral("✕"));
    remove->setToolTip(tr("删除"));
    connect(remove, &QToolButton::clicked, this, [this, id] { removeRule(id); });

    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(10, 8, 6, 8);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    grid->addWidget(name, 0, 0);
    grid->setColumnStretch(0, 1);
    grid->addWidget(toggle, 0, 1, Qt::AlignTop | Qt::AlignHCenter);
    grid->addWidget(edit, 0, 2, Qt::AlignTop);
    grid->addWidget(remove, 0, 3, Qt::AlignTop);
    grid->addWidget(detail, 1, 0, 1, 4);
    return row;
}

// 一行：
//   FLASH_TARGET  [0x1234        ▾] ✕
//   流程里写 ${FLASH_TARGET}
// 下拉框可以直接打字，也可以选文件区里的标签或文件名(固件按 CRC 打标签时，选一个就同时定了目标 CRC 和要传的固件)
QWidget *FlowPanel::createVariableRow(const QString &name, const QString &value)
{
    auto *row = new QFrame;
    row->setProperty("role", "commandRow");

    // 变量名没有空格(FLASH_TARGET_CRC)，折行折不开：放不下时末尾变「…」，不把整个列表撑宽
    auto *label = new ElidedLabel(name, row);
    label->setProperty("role", "commandName");

    const FileStore::Match fileBy = m_store->variableFileBy(name);

    // 变量类型：默认是普通文本；也可以绑定一个文件(按标签或文件名找)。
    // 绑定文件的变量在「传输文件」里代表那个文件，在条件、发送里代表它的值(比如 0x1234)
    auto *kind = new QComboBox(row);
    kind->addItem(tr("文本"), int(FileStore::Match::Any));
    kind->addItem(tr("文件 · 按标签"), int(FileStore::Match::Tag));
    kind->addItem(tr("文件 · 按文件名"), int(FileStore::Match::Name));
    kind->setCurrentIndex(qMax(0, kind->findData(int(fileBy))));
    // 宽度按「最少显示几个字」算，不按最长的选项撑开：侧边栏窄时能缩
    kind->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    kind->setMinimumContentsLength(4);
    kind->setToolTip(tr("文本 —— 普通变量，值是一段文字\n"
                        "文件 · 按标签 —— 值从文件区的标签里选，「传输文件」用它时只按标签找文件\n"
                        "文件 · 按文件名 —— 值从文件区的文件名里选，「传输文件」用它时只按文件名找"));

    // 值：文本类型就是普通输入框；文件类型是可搜索的下拉框(按文件夹分组)
    QWidget *valueWidget = nullptr;
    std::function<QString()> currentValue;  // 取现在填的值(两种控件取法不一样)
    const Automation::VariableInput input = m_store->variableInput(name);
    if (fileBy == FileStore::Match::Any && !input.choices.isEmpty()) {
        // 有可选值：只能从里面选
        auto *box = new QComboBox(row);
        box->addItems(input.choices);
        box->setCurrentIndex(qMax(0, box->findText(value)));
        connect(box, &QComboBox::activated, this, [this, name, box, kind] {
            setVariable(name, box->currentText(), FileStore::Match(kind->currentData().toInt()), m_store->isKept(name));
        });
        currentValue = [box] { return box->currentText(); };
        valueWidget = box;
    } else if (fileBy == FileStore::Match::Any) {
        auto *edit = new QLineEdit(value, row);
        if (input.min || input.max) {
            QStringList range;
            if (input.min) range.append(tr("最小 %1").arg(*input.min));
            if (input.max) range.append(tr("最大 %1").arg(*input.max));
            edit->setPlaceholderText(range.join(QStringLiteral("，")));
            edit->setToolTip(tr("数字，%1").arg(range.join(QStringLiteral("，"))));
        }
        edit->setPlaceholderText(tr("变量的值"));
        connect(edit, &QLineEdit::editingFinished, this, [this, name, edit, kind] {
            setVariable(name, edit->text(), FileStore::Match(kind->currentData().toInt()), m_store->isKept(name));
        });
        edit->setProperty("variableName", name);  // 保留的变量被流程改了：按名字找到这一格更新(见构造函数)
        currentValue = [edit] { return edit->text(); };
        valueWidget = edit;
    } else {
        auto *box = new QComboBox(row);
        box->setEditable(true);  // 可编辑的下拉框：既能选，也能自己打字
        box->setInsertPolicy(QComboBox::NoInsert);  // 打的字不往列表里加
        // std::make_shared：几个 lambda 共用同一张表，最后一个 lambda 没了表才释放
        const auto values = std::make_shared<QHash<QString, QString>>(fillVariableBox(box, fileBy));
        box->setCurrentText(value);
        box->setToolTip(tr("从下拉框里选，也可以打几个字搜索(标签、文件名、文件夹都行)"));
        box->setMinimumContentsLength(6);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        // 选中的是「0x1234    主控固件」这样的显示文字，换回真正的值「0x1234」
        currentValue = [box, values] { return values->value(box->currentText(), box->currentText()); };
        // 选了一项、或者打完字按回车 / 点到别处，才算改完。setVariable 里没变就不动，几个信号都来也只换一次配置
        auto commit = [this, name, box, kind, currentValue] {
            const QString v = currentValue();
            if (v != box->currentText())
                box->setEditText(v);
            setVariable(name, v, FileStore::Match(kind->currentData().toInt()), m_store->isKept(name));
        };
        connect(box, &QComboBox::activated, this, commit);
        connect(box->lineEdit(), &QLineEdit::editingFinished, this, commit);
        // 搜索候选里选了一项：它先把整行文字填进输入框，等它填完(下一轮事件循环)再换成值
        connect(box->completer(), qOverload<const QString &>(&QCompleter::activated), this,
                [box, commit] { QTimer::singleShot(0, box, commit); });
        valueWidget = box;
    }
    valueWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    // 换类型：值先留着(比如从文本改成按标签，原来写的 0x1234 正好是标签)
    connect(kind, &QComboBox::activated, this, [this, name, kind, currentValue] {
        setVariable(name, currentValue(), FileStore::Match(kind->currentData().toInt()), m_store->isKept(name));
    });

    // 保留值：流程之间不重置，所有流程共用，流程改了它就写回配置(重启也在)。计数、跨流程的阶段用它。
    // 放在第一排(名字右边)，做成跟规则启用一样的小开关；开着时名字后面标「· 保留」
    const bool kept = m_store->isKept(name);
    QStringList marks;
    if (kept)
        marks.append(tr("保留"));
    if (input.ask)
        marks.append(tr("运行前问"));
    if (!marks.isEmpty())
        label->setFullText(QStringLiteral("%1 · %2").arg(name, marks.join(QStringLiteral(" · "))));
    if (!input.label.isEmpty())
        label->setToolTip(input.label);
    auto *keepLabel = new QLabel(tr("保留值"), row);
    keepLabel->setProperty("role", "commandContent");
    auto *keep = new SwitchView(row);
    keep->setObjectName(QStringLiteral("keepSwitch"));
    keep->setFixedSize(34, 20);
    keep->setOn(kept);
    const QString keepTip = tr("保留值：每次流程开始不回到这里填的值，接着用上次的值；所有流程共用，程序重启也保留。\n"
                               "流程改了它，这一格跟着变；在这里改值就是重置(比如计数清零)");
    keep->setToolTip(keepTip);
    keepLabel->setToolTip(keepTip);
    connect(keep, &QAbstractButton::clicked, this, [this, name, kind, currentValue, keep] {
        keep->setOn(!keep->isOn());
        // 改配置会重建整个列表：等圆钮滑完再改，不然动画看不到
        const bool on = keep->isOn();
        const QString value = currentValue();
        const auto fileBy = FileStore::Match(kind->currentData().toInt());
        QTimer::singleShot(150, this, [this, name, value, fileBy, on] { setVariable(name, value, fileBy, on); });
    });

    auto *remove = new QToolButton(row);
    remove->setObjectName(QStringLiteral("closeButton"));
    remove->setText(QStringLiteral("✕"));
    remove->setToolTip(tr("删除"));
    connect(remove, &QToolButton::clicked, this, [this, name] { removeVariable(name); });

    auto *settings = new QToolButton(row);
    settings->setObjectName(QStringLiteral("variableSettings"));
    settings->setText(QStringLiteral("⚙"));
    settings->setToolTip(tr("运行前询问、可选值、数字范围"));
    connect(settings, &QToolButton::clicked, this, [this, name] { editVariableInput(name); });

    // 一行，放不下末尾变「…」：折行的标签在卡片里高度算不准，会压到卡片底边(用户截图)
    auto *usage = new ElidedLabel(fileBy == FileStore::Match::Any
                                      ? tr("在条件、发送内容旁边点「变量」插入")
                                      : tr("「传输文件」里选它就是这个文件；在条件里用是它的值"),
                                  row);
    usage->setProperty("role", "commandContent");
    HelpText::attach(usage);

    // 文件类型的变量：这台电脑的文件区里有没有这个文件、文件在不在。不弹窗，就在这张卡片里标红
    ElidedLabel *problem = nullptr;
    if (fileBy != FileStore::Match::Any && !value.isEmpty() && !Automation::hasVariable(value)) {
        QString reason;
        const int index = m_files->find(value, fileBy, &reason);
        if (index >= 0 && !QFileInfo::exists(m_files->at(index).path))
            reason = tr("这台电脑上找不到「%1」(「文件」标签里可以在文件夹里找)").arg(m_files->at(index).name);
        if (!reason.isEmpty()) {
            problem = new ElidedLabel(reason, row);
            problem->setObjectName(QStringLiteral("variableFileProblem"));
            problem->setProperty("role", "hintError");
        }
    }

    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(10, 8, 6, 8);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(2);
    // 分两排：侧边栏窄，变量名 + 类型 + 值 + ✕ 排一行会比侧边栏还宽，把整个列表撑出去(右边被裁掉)
    //   FLASH_TARGET · 保留      保留值 [◯ ] ✕
    //   [文件 · 按标签 ▾] [0x1234     ▾]
    //   说明
    auto *values = new QHBoxLayout;
    values->setSpacing(6);
    values->addWidget(kind, 1);  // 两个平分第二排的宽度
    values->addWidget(valueWidget, 1);
    auto *header = new QHBoxLayout;
    header->setSpacing(6);
    header->addWidget(label, 1);
    header->addWidget(keepLabel);
    header->addWidget(keep);
    header->addSpacing(4);
    header->addWidget(settings);
    header->addWidget(remove);
    grid->addLayout(header, 0, 0);
    grid->addLayout(values, 1, 0);
    grid->addWidget(usage, 2, 0);
    if (problem)
        grid->addWidget(problem, 3, 0);
    return row;
}

QHash<QString, QString> FlowPanel::variableKinds() const
{
    QHash<QString, QString> kinds;
    for (auto it = m_store->variables().cbegin(); it != m_store->variables().cend(); ++it) {
        const FileStore::Match by = m_store->variableFileBy(it.key());
        if (by == FileStore::Match::Tag)
            kinds.insert(it.key(), tr("文件 · 按标签"));
        else if (by == FileStore::Match::Name)
            kinds.insert(it.key(), tr("文件 · 按文件名"));
    }
    return kinds;
}

QHash<QString, QString> FlowPanel::fillVariableBox(QComboBox *box, FileStore::Match fileBy) const
{
    QHash<QString, QString> values;
    if (!m_files)
        return values;

    // 每一项：显示的文字、真正的值、所在的文件夹
    struct Choice
    {
        QString text;
        QString value;
    };
    const QStringList folders = m_files->folders();
    const bool grouped = !(folders.size() == 1 && folders.first().isEmpty());
    auto *completerModel = new QStandardItemModel(box);  // 搜索用：每项带上文件夹，打文件夹名也能搜到
    for (const QString &folder : folders) {
        QList<Choice> choices;
        for (int i = 0; i < m_files->count(); ++i) {
            const FileEntry &file = m_files->at(i);
            if (file.folder != folder)
                continue;
            if (fileBy != FileStore::Match::Name) {
                for (const QString &tag : file.tags)
                    choices.append({tr("%1    %2").arg(tag, file.name), tag});
            }
            if (fileBy != FileStore::Match::Tag)
                choices.append({file.name, file.name});
        }
        if (choices.isEmpty())
            continue;
        // 子文件夹写完整路径：主控 / Flash
        const QString folderName = folder.isEmpty() ? tr("未分类") : QString(folder).replace(QLatin1Char('/'), QStringLiteral(" / "));
        if (grouped) {
            // 组标题：灰的、点不了。QComboBox 默认的数据模型是 QStandardItemModel，能单独设每一项
            box->addItem(tr("── %1 ──").arg(folderName));
            if (auto *model = qobject_cast<QStandardItemModel *>(box->model()))
                model->item(box->count() - 1)->setEnabled(false);
        }
        for (const Choice &choice : std::as_const(choices)) {
            box->addItem(choice.text, choice.value);
            values.insert(choice.text, choice.value);
            const QString searchText = grouped ? tr("%1    · %2").arg(choice.text, folderName) : choice.text;
            auto *item = new QStandardItem(searchText);
            completerModel->appendRow(item);
            values.insert(searchText, choice.value);
        }
    }

    // 打字搜索：QCompleter 是输入框下面弹出的候选列表。MatchContains：包含就算，不用从头对上
    auto *completer = new QCompleter(completerModel, box);
    completer->setFilterMode(Qt::MatchContains);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setCompletionMode(QCompleter::PopupCompletion);
    box->setCompleter(completer);
    // 下拉列表按最长的一项定宽，标签后面的文件名不被截掉
    box->view()->setMinimumWidth(box->view()->sizeHintForColumn(0) + 24);
    return values;
}

void FlowPanel::newVariable()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("新建变量"),
                                               tr("变量名(字母、数字、下划线，比如 FLASH_TARGET)："),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!Automation::isValidVariableName(name)) {
        QMessageBox::warning(this, tr("没有新建"), tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(name));
        return;
    }
    if (m_store->variables().contains(name)) {
        QMessageBox::warning(this, tr("没有新建"), tr("已经有变量「%1」了").arg(name));
        return;
    }
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    variables.insert(name, QString());  // 默认是普通文本变量，值在那一行里填；要绑定文件就把类型改成「文件」
    applyVariables(variables, tr("没有新建"));
}

void FlowPanel::setVariable(const QString &name, const QString &value, FileStore::Match fileBy, bool keep)
{
    if (m_settingVariable
        || (m_store->variables().value(name) == value && m_store->variableFileBy(name) == fileBy
            && m_store->isKept(name) == keep))
        return;
    // QScopedValueRollback：这个函数结束时(不管从哪返回)把 m_settingVariable 改回原来的值，
    // 跟进临界区关中断、出来再开一个意思，不会忘了恢复
    const QScopedValueRollback guard(m_settingVariable, true);
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    // 从原来的写法改：运行前询问、可选值、范围这些设置留着
    QJsonObject object = variables.value(name).isObject() ? variables.value(name).toObject() : QJsonObject();
    object.insert("value", value);
    object.remove("fileBy");
    object.remove("static");
    object.remove("keep");
    if (fileBy != FileStore::Match::Any)
        object.insert("fileBy", FileStore::matchKey(fileBy));
    if (keep)
        object.insert("static", true);
    if (object.size() == 1)
        variables.insert(name, value);  // 只有值：照简单写法
    else
        variables.insert(name, object);
    if (!applyVariables(variables, tr("没有改")))
        rebuild();  // 换不上：下拉框里还是刚才打的字，按配置重新显示
}

void FlowPanel::editVariableInput(const QString &name)
{
    const Automation::VariableInput input = m_store->variableInput(name);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("变量「%1」怎么填").arg(name));
    auto *ask = new QCheckBox(tr("每次运行用到它的流程前问一下(序列号、批次、型号这类每次不一样的)"), &dialog);
    ask->setChecked(input.ask);
    auto *label = new QLineEdit(input.label, &dialog);
    label->setPlaceholderText(tr("问的时候显示的说明，比如「板子序列号」；不填显示变量名"));
    auto *choices = new QLineEdit(input.choices.join(QStringLiteral(", ")), &dialog);
    choices->setPlaceholderText(tr("比如 A, B, C；填了就只能从这几个里选(下拉框)"));
    auto *minimum = new QLineEdit(input.min ? QString::number(*input.min, 'g', 15) : QString(), &dialog);
    minimum->setPlaceholderText(tr("不限"));
    auto *maximum = new QLineEdit(input.max ? QString::number(*input.max, 'g', 15) : QString(), &dialog);
    maximum->setPlaceholderText(tr("不限"));
    auto *note = new QLabel(tr("最小值、最大值填了，这个变量就只能填数字。可选值和范围只能设一种"), &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(ask);
    form->addRow(tr("说明"), label);
    form->addRow(tr("可选值"), choices);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(note);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    QJsonObject variables = m_store->toJson().value("variables").toObject();
    QJsonObject object = variables.value(name).isObject() ? variables.value(name).toObject()
                                                          : QJsonObject{{"value", variables.value(name)}};
    for (const char *key : {"ask", "label", "choices", "min", "max"})
        object.remove(QLatin1String(key));
    if (ask->isChecked())
        object.insert("ask", true);
    if (!label->text().trimmed().isEmpty())
        object.insert("label", label->text().trimmed());
    static const QRegularExpression separators(QStringLiteral("[,，]"));
    QJsonArray list;
    for (const QString &choice : choices->text().split(separators, Qt::SkipEmptyParts))
        if (!choice.trimmed().isEmpty()) list.append(choice.trimmed());
    if (!list.isEmpty())
        object.insert("choices", list);
    // 范围：填了不是数字的，原样写成文字，读配置时会说清楚哪里不对
    for (const auto &[key, edit] : {std::pair{"min", minimum}, std::pair{"max", maximum}}) {
        const QString text = edit->text().trimmed();
        if (text.isEmpty())
            continue;
        bool ok = false;
        const double number = text.toDouble(&ok);
        object.insert(QLatin1String(key), ok ? QJsonValue(number) : QJsonValue(text));
    }
    variables.insert(name, object);
    applyVariables(variables, tr("没有改"));
}

void FlowPanel::removeVariable(const QString &name)
{
    if (QMessageBox::question(this, tr("删除变量"), tr("删除变量「%1」？").arg(name)) != QMessageBox::Yes)
        return;
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    variables.remove(name);
    applyVariables(variables, tr("没有删除"));  // 还有流程在用的话会说是哪个
}

bool FlowPanel::applyVariables(const QJsonObject &variables, const QString &failTitle)
{
    QJsonObject json = m_store->toJson();
    json.insert("variables", variables);
    const QStringList errors = applyConfig(json);
    if (errors.isEmpty())
        return true;
    QMessageBox::warning(this, failTitle, errors.join('\n'));
    return false;
}

// 编辑整份配置。一边改一边检查：JSON 格式、步骤写法、调用关系有错就红字提示，「保存」变灰
void FlowPanel::editJson()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("编辑流程和规则"));
    dialog.resize(620, 560);

    auto *editor = new QPlainTextEdit(&dialog);
    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    // 新建的空方案：最上面带一份格式说明(注释)，不知道怎么写时看它，或者整个复制给 AI
    const bool empty = m_store->flows().isEmpty() && m_store->rules().isEmpty() && !m_store->hasUnparsed();
    editor->setPlainText((empty ? commentedReference() : QString()) + prettyJson(m_store->toJson()));
    if (empty)  // 光标放到最后：一打开看到的就是下面的配置，往上翻是说明
        editor->moveCursor(QTextCursor::End);

    auto *message = new QLabel(&dialog);
    message->setProperty("role", "hint");
    message->setWordWrap(true);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);  // 报错能选中复制

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    // 左下角「格式说明」：预览说明、复制给 AI。AI 生成的 JSON 就是贴回这里，所以放在这里最顺手
    auto *referenceButton = new QPushButton(tr("格式说明"), &dialog);
    referenceButton->setToolTip(tr("看每个字段怎么写；可以连同当前配置一起复制给 AI"));
    buttons->addButton(referenceButton, QDialogButtonBox::ResetRole);  // ResetRole 的按钮排在左边
    connect(referenceButton, &QPushButton::clicked, &dialog, [this, &dialog] { showReference(&dialog); });

    // 有错时出现「复制错误给 AI」：AI 写的配置读不进来，把错误和这份配置一起复制，贴回给 AI 让它改。
    // 程序的检查比任何说明都准，一般来回一两次就对了
    auto *fixButton = new QPushButton(tr("复制错误给 AI"), &dialog);
    fixButton->setToolTip(tr("把下面的错误和编辑框里的配置一起复制，粘贴给 AI 让它改好再贴回来"));
    buttons->addButton(fixButton, QDialogButtonBox::ResetRole);
    QStringList currentErrors;
    connect(fixButton, &QPushButton::clicked, &dialog, [&, fixButton] {
        QGuiApplication::clipboard()->setText(
            QStringLiteral("Velix rejected this automation config. Fix ALL errors below and output the complete corrected "
                           "JSON only (no explanation). Error messages are in Chinese; they name the flow / step / field.\n\n"
                           "## Errors\n\n- %1\n\n## Config\n\n```json\n%2\n```\n")
                .arg(currentErrors.join(QStringLiteral("\n- ")), stripCommentLines(editor->toPlainText()).trimmed()));
        fixButton->setText(tr("已复制 ✓"));
        QTimer::singleShot(2000, fixButton, [fixButton] { fixButton->setText(QObject::tr("复制错误给 AI")); });
    });

    QJsonObject parsed;
    auto check = [&] {
        QJsonParseError parseError;
        // 整行 // 开头的注释先去掉(格式说明、AI 写的注释)，剩下的才是 JSON
        const QString text = stripCommentLines(editor->toPlainText());
        const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
        QStringList errors;
        QStringList warnings;
        if (parseError.error != QJsonParseError::NoError) {
            errors.append(jsonErrorText(text, parseError));
        } else if (!document.isObject()) {
            errors.append(tr("最外面要是一个 { } 对象"));
        } else {
            parsed = document.object();
            // 先读进一个临时的存储里试一下，真正的配置要点了「保存」才换
            AutomationStore trial;
            trial.load(parsed, m_commands, &errors, &warnings);
        }

        QStringList lines;
        if (!errors.isEmpty()) {
            lines = errors;
        } else {
            lines.append(tr("没有问题，可以保存"));
            for (const QString &warning : std::as_const(warnings))
                lines.append(tr("提醒：%1").arg(warning));
            if (m_running)
                lines.append(tr("保存会停止正在运行的流程"));
        }
        message->setText(lines.join('\n'));
        message->setProperty("error", !errors.isEmpty());
        currentErrors = errors;
        fixButton->setVisible(!errors.isEmpty());
        Theme::repolish(message);
        buttons->button(QDialogButtonBox::Save)->setEnabled(errors.isEmpty());
    };
    connect(editor, &QPlainTextEdit::textChanged, &dialog, check);
    check();

    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(editor, 1);
    layout->addWidget(message);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;
    QStringList errors;
    if (!m_store->load(parsed, m_commands, &errors))  // 上面检查过，正常不会走到这里
        QMessageBox::warning(this, tr("没有保存"), errors.join('\n'));
}

void FlowPanel::loadExample()
{
    m_store->load(AutomationStore::example(), m_commands, nullptr);
}

QStringList FlowPanel::applyConfig(const QJsonObject &json)
{
    if (m_running) {
        const auto answer = QMessageBox::question(this, tr("流程正在运行"), tr("保存会停止正在运行的流程，继续吗？"));
        if (answer != QMessageBox::Yes)
            return {tr("没有保存：流程正在运行")};
    }
    QStringList errors;
    m_store->load(json, m_commands, &errors);  // 整体校验，有错配置不变
    return errors;
}

void FlowPanel::editFlow(const QString &id)
{
    Flow flow;
    if (const Flow *existing = m_store->findFlow(id)) {
        flow = *existing;
    } else {
        // 新流程：编号自动取 flow1、flow2……里没用过的。规则、调用子流程按编号找它，名字随便改
        int n = 1;
        while (m_store->findFlow(QStringLiteral("flow%1").arg(n)))
            ++n;
        flow.id = QStringLiteral("flow%1").arg(n);
        flow.name = tr("新流程 %1").arg(n);
    }

    // 保存时：把这个流程放进整份配置(替换同编号的，或者加在最后)，交给 applyConfig 检查和换上
    FlowDialog dialog(flow, m_store->flows(), m_commands, m_files, m_store->variables(), variableKinds(),
                      [this](const Flow &edited) {
        QJsonObject json = m_store->toJson();
        QJsonArray flows = json.value("flows").toArray();
        bool replaced = false;
        for (int i = 0; i < flows.size(); ++i) {
            if (flows.at(i).toObject().value("id").toString() == edited.id) {
                flows.replace(i, edited.toJson());
                replaced = true;
            }
        }
        if (!replaced)
            flows.append(edited.toJson());
        json.insert("flows", flows);
        return applyConfig(json);
    }, this);
    dialog.exec();
}

void FlowPanel::removeFlow(const QString &id)
{
    const Flow *flow = m_store->findFlow(id);
    if (!flow)
        return;
    // 有规则要启动它：先说清楚是哪条，不然删了规则就指向一个不存在的流程
    QStringList users;
    for (const Rule &rule : m_store->rules()) {
        if (rule.startFlow == id)
            users.append(tr("「%1」").arg(rule.name));
    }
    if (!users.isEmpty()) {
        QMessageBox::information(this, tr("没有删除"),
                                 tr("规则 %1 要启动流程「%2」，先把规则删掉或者改成启动别的流程")
                                     .arg(users.join(QStringLiteral("、")), flow->name));
        return;
    }
    if (QMessageBox::question(this, tr("删除流程"), tr("删除流程「%1」？").arg(flow->name)) != QMessageBox::Yes)
        return;

    QJsonObject json = m_store->toJson();
    QJsonArray flows;
    for (const QJsonValue &value : json.value("flows").toArray()) {
        if (value.toObject().value("id").toString() != id)
            flows.append(value);
    }
    json.insert("flows", flows);
    // 它是「连接后自动运行」的流程：删了就不自动运行了，不拦着
    if (json.value("onConnect").toObject().value("flow").toString() == id)
        json.remove("onConnect");
    // 还有规则要启动它、或者别的流程调用它，就删不了，告诉用户是哪个
    const QStringList errors = applyConfig(json);
    if (!errors.isEmpty())
        QMessageBox::warning(this, tr("没有删除"), errors.join('\n'));
}

void FlowPanel::editRule(const QString &id)
{
    Rule rule;
    bool found = false;
    for (const Rule &existing : m_store->rules()) {
        if (existing.id == id) {
            rule = existing;
            found = true;
        }
    }
    if (!found) {
        int n = 1;
        auto taken = [this](const QString &candidate) {
            return std::any_of(m_store->rules().cbegin(), m_store->rules().cend(),
                               [&](const Rule &r) { return r.id == candidate; });
        };
        while (taken(QStringLiteral("rule%1").arg(n)))
            ++n;
        rule.id = QStringLiteral("rule%1").arg(n);
        rule.name = tr("新规则 %1").arg(n);
        rule.condition.op = Automation::Condition::Op::Contains;  // 最常用的：整行包含某段文字
    }

    RuleDialog dialog(rule, m_store->flows(), [this](const Rule &edited) {
        QJsonObject json = m_store->toJson();
        QJsonArray rules = json.value("rules").toArray();
        bool replaced = false;
        for (int i = 0; i < rules.size(); ++i) {
            if (rules.at(i).toObject().value("id").toString() == edited.id) {
                rules.replace(i, edited.toJson());
                replaced = true;
            }
        }
        if (!replaced)
            rules.append(edited.toJson());
        json.insert("rules", rules);
        return applyConfig(json);
    }, this);
    dialog.setVariables(m_store->variables(), variableKinds());
    dialog.exec();
}

void FlowPanel::removeRule(const QString &id)
{
    QJsonObject json = m_store->toJson();
    QJsonArray rules;
    QString name;
    for (const QJsonValue &value : json.value("rules").toArray()) {
        if (value.toObject().value("id").toString() == id)
            name = value.toObject().value("name").toString();
        else
            rules.append(value);
    }
    if (QMessageBox::question(this, tr("删除规则"), tr("删除规则「%1」？").arg(name)) != QMessageBox::Yes)
        return;
    json.insert("rules", rules);
    const QStringList errors = applyConfig(json);
    if (!errors.isEmpty())
        QMessageBox::warning(this, tr("没有删除"), errors.join('\n'));
}

// ---------- 方案 ----------

void FlowPanel::rebuildProfiles()
{
    const QSignalBlocker blocker(m_profileBox);
    m_profileBox->clear();
    for (int i = 0; i < m_profiles->count(); ++i)
        m_profileBox->addItem(m_profiles->at(i).name);
    m_profileBox->setCurrentIndex(m_profiles->currentIndex());
}

bool FlowPanel::confirmStop(const QString &action)
{
    if (!m_running)
        return true;
    return QMessageBox::question(this, tr("流程正在运行"), tr("%1会停止正在运行的流程，继续吗？").arg(action))
           == QMessageBox::Yes;
}

void FlowPanel::switchProfile(int index)
{
    if (index == m_profiles->currentIndex())
        return;
    if (!confirmStop(tr("切换方案"))) {
        rebuildProfiles();  // 下拉框退回原来的方案
        return;
    }
    const QStringList errors = m_profiles->switchTo(index);
    if (!errors.isEmpty()) {
        QMessageBox::warning(this, tr("流程配置读不进来"),
                             tr("方案「%1」的流程配置有问题，先原样留着，点「编辑 JSON」改好以后才能用：\n\n%2")
                                 .arg(m_profiles->currentName(), errors.join('\n')));
    }
}

void FlowPanel::newProfile()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("新建方案"),
                                               tr("方案名字(比如 产线烧录、老化测试)："),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok)
        return;
    QString error;
    const int index = m_profiles->create(name, &error);
    if (index < 0) {
        QMessageBox::warning(this, tr("没有新建"), error);
        return;
    }
    switchProfile(index);  // 新建是为了马上往里加流程，直接换过去
}

void FlowPanel::renameProfile()
{
    const int index = m_profiles->currentIndex();
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("重命名方案"), tr("新名字："), QLineEdit::Normal,
                                               m_profiles->currentName(), &ok);
    if (!ok)
        return;
    QString error;
    if (!m_profiles->rename(index, name, &error))
        QMessageBox::warning(this, tr("没有改名"), error);
}

void FlowPanel::removeProfile()
{
    if (m_profiles->count() == 1) {
        QMessageBox::information(this, tr("没有删除"), tr("至少要留一个方案"));
        return;
    }
    const QString name = m_profiles->currentName();
    if (QMessageBox::question(this, tr("删除方案"),
                              tr("删除方案「%1」？\n\n里面的流程、规则和文件区列表都会删掉"
                                 "(电脑上的文件本身不受影响)。想留个备份可以先「导出」。").arg(name))
        != QMessageBox::Yes)
        return;
    if (!confirmStop(tr("删除正在用的方案")))
        return;
    QString error;
    if (!m_profiles->remove(m_profiles->currentIndex(), &error))
        QMessageBox::warning(this, tr("没有删除"), error);
}

// 导入成一个新方案，再换过去。文件可以是导出的方案，也可以是只有流程和规则的配置
void FlowPanel::importProfile()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("导入方案"), QString(),
                                                      tr("方案或流程配置 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("没有导入"), tr("打不开文件：%1").arg(file.errorString()));
        return;
    }
    const QString text = stripCommentLines(QString::fromUtf8(file.readAll()));  // AI 生成的文件可能带 // 注释行
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        QMessageBox::warning(this, tr("没有导入"),
                             parseError.error != QJsonParseError::NoError ? jsonErrorText(text, parseError)
                                                                          : tr("最外面要是一个 { } 对象"));
        return;
    }

    // 方案里有「运行程序」步骤：等于让写方案的人在这台电脑上执行命令，先让用户看一眼要运行什么
    QStringList programs;
    std::function<void(const QJsonValue &)> findPrograms = [&](const QJsonValue &value) {
        if (value.isArray()) {
            for (const QJsonValue &item : value.toArray()) findPrograms(item);
        } else if (value.isObject()) {
            const QJsonObject object = value.toObject();
            if (object.value("type").toString() == QLatin1String("run")) {
                QStringList command{object.value("program").toString()};
                for (const QJsonValue &argument : object.value("arguments").toArray()) command.append(argument.toString());
                if (!programs.contains(command.join(' '))) programs.append(command.join(' '));
            }
            for (auto it = object.begin(); it != object.end(); ++it) findPrograms(it.value());
        }
    };
    findPrograms(document.object());
    if (!programs.isEmpty()
        && QMessageBox::warning(this, tr("导入方案"),
                                tr("这个方案里的流程会在你的电脑上运行这些程序：\n\n%1\n\n"
                                   "只导入来源可信的方案。确定导入吗？").arg(programs.join('\n')),
                                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
               != QMessageBox::Yes)
        return;

    QStringList errors;
    // completeBaseName：文件名去掉最后的扩展名，boot5.json → boot5。文件里没写方案名字时用它
    const int index = m_profiles->importProfile(document.object(), QFileInfo(path).completeBaseName(), &errors);
    if (index < 0) {
        QMessageBox::warning(this, tr("没有导入"), errors.join('\n'));
        return;
    }
    if (!confirmStop(tr("换到导入的方案"))) {
        QMessageBox::information(this, tr("已导入"),
                                 tr("已导入为方案「%1」，在上面的下拉框里可以换过去").arg(m_profiles->at(index).name));
        return;
    }
    switchProfile(index);
}

void FlowPanel::exportProfile()
{
    const QString name = m_profiles->currentName();
    const QString path = QFileDialog::getSaveFileName(this, tr("导出方案"), name + QStringLiteral(".json"),
                                                      tr("方案 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("没有导出"), tr("写不了文件：%1").arg(file.errorString()));
        return;
    }
    file.write(prettyJson(m_profiles->exportProfile(m_profiles->currentIndex())).toUtf8());
}

// 「复制给 AI」的内容：
//   格式说明全文
//   当前方案的配置(AI 可以在它的基础上改，也能照着学写法)
//   最后留一段让用户填需求
// 复制给 AI 的全部内容。说明和标题用英文(AI 读起来最省)，用户要填的地方带中文提示
QString FlowPanel::aiText() const
{
    // 文件区清单：AI 写 transfer 的 file 要用这些名字 / 标签，自动带上，用户不用自己打
    QStringList files;
    for (int i = 0; m_files && i < m_files->count(); ++i) {
        const FileEntry &file = m_files->at(i);
        QString line = QStringLiteral("- name: \"%1\"").arg(file.name);
        if (!file.tags.isEmpty())
            line += QStringLiteral("; tags: \"%1\"").arg(file.tags.join(QStringLiteral("\", \"")));
        if (!file.folder.isEmpty())
            line += QStringLiteral("; folder: %1").arg(file.folder);
        files.append(line);
    }
    return aiSpecText()
           + QStringLiteral("\n---\n\n## Current config (profile \"%1\") — modify it or reuse its patterns\n\n```json\n%2\n```\n\n"
                            "## File area (for transfer.file)\n\n%3\n\n"
                            "## User request\n\n")
                 .arg(m_profiles->currentName(), prettyJson(m_store->toJson()),
                      files.isEmpty() ? QStringLiteral("(empty)") : files.join(QLatin1Char('\n')))
           + tr("Device output, verbatim(设备打印的原样文字，空格不要改)：\n\n\n"
                "Goal(我要做的事)：\n\n");
}

// 预览格式说明。QTextBrowser 能直接显示 Markdown(setMarkdown)：标题、表格、代码块都排好版
void FlowPanel::showReference(QWidget *parent)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("流程 JSON 格式说明"));
    dialog.resize(760, 680);

    auto *browser = new QTextBrowser(&dialog);
    browser->setOpenExternalLinks(true);
    browser->setMarkdown(referenceText());

    // 复制按钮：点了按钮上的字变成「已复制 ✓」，2 秒后变回来
    auto copyButton = [&dialog](const QString &text, const QString &tip, std::function<QString()> content) {
        auto *button = new QPushButton(text, &dialog);
        button->setToolTip(tip);
        QObject::connect(button, &QPushButton::clicked, &dialog, [button, text, content] {
            // QClipboard：系统剪贴板，跟 ⌘C / Ctrl+C 复制的是同一个
            QGuiApplication::clipboard()->setText(content());
            button->setText(QObject::tr("已复制 ✓"));
            QTimer::singleShot(2000, button, [button, text] { button->setText(text); });
        });
        return button;
    };
    QPushButton *forAi = copyButton(tr("复制给 AI"),
                                    tr("说明 + 当前方案的配置 + 写需求的地方。粘贴给 AI，在最后写上需求"),
                                    [this] { return aiText(); });
    forAi->setProperty("role", "primary");
    QPushButton *guideOnly = copyButton(tr("只复制说明"), tr("只复制给 AI 的英文精简说明"), [] { return aiSpecText(); });
    auto *close = new QPushButton(tr("关闭"), &dialog);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);

    auto *hint = new QLabel(tr("「复制给 AI」复制的是英文精简版说明(AI 读起来更省)，带上当前方案的配置、文件区清单和写需求的地方。"
                               "AI 生成的 JSON 贴回「编辑 JSON」"),
                            &dialog);
    hint->setProperty("role", "note");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    auto *row = new QHBoxLayout;
    row->addWidget(forAi);
    row->addWidget(guideOnly);
    row->addStretch();
    row->addWidget(close);

    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(browser, 1);
    layout->addWidget(hint);
    layout->addLayout(row);
    dialog.exec();
}

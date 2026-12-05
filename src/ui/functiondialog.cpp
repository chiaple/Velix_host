#include "ui/functiondialog.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/functionscript.h"
#include "data/pluginregistry.h"
#include "ui/helptext.h"
#include "ui/virtualchannelgrapheditor.h"

namespace {
const QString kDefaultColor = QStringLiteral("#3b82f6");

void setError(QLabel *label, bool error)
{
    label->setProperty("error", error);
    label->style()->unpolish(label);
    label->style()->polish(label);
}
}  // namespace

FunctionDialog::FunctionDialog(ChannelStore *store, FunctionManager *functions, int index, QWidget *parent)
    : QDialog(parent)
    , m_store(store)
    , m_functions(functions)
    , m_index(functions && index >= 0 && index < functions->functionCount() ? index : -1)
    , m_color(kDefaultColor)
{
    setWindowTitle(m_index < 0 ? tr("新增 function") : tr("编辑 function"));
    resize(780, 860);

    m_checkTimer = new QTimer(this);
    m_checkTimer->setSingleShot(true);
    m_checkTimer->setInterval(300);
    connect(m_checkTimer, &QTimer::timeout, this, [this] {
        refreshTrialInputs();
        checkDefinition();
    });

    m_name = new QLineEdit(this);
    m_unit = new QLineEdit(this);
    m_graph = new VirtualChannelGraphEditor(store, this);

    m_kind = new QComboBox(this);
    m_kind->setObjectName(QStringLiteral("functionKind"));
    m_kind->addItem(tr("内置运算"), int(FunctionDefinition::Kind::Graph));
    m_kind->addItem(tr("C++ 插件"), int(FunctionDefinition::Kind::Plugin));
    m_kind->setToolTip(tr("内置运算：从信号源开始，依次经过加减乘除、滤波、窗口统计、频谱等处理步骤，得到一路输出。\n"
                          "C++ 插件：使用已安装的信号处理插件(.vxplugin)，适合内置运算无法实现的算法，可有多路输出。"));

    m_runMode = new QComboBox(this);
    m_runMode->setObjectName(QStringLiteral("functionRunMode"));
    m_runMode->addItem(tr("跟随输入"), int(FunctionDefinition::RunMode::FollowInput));
    m_runMode->addItem(tr("持续生成"), int(FunctionDefinition::RunMode::Generate));
    m_runMode->setToolTip(tr("跟随输入：只在收到设备数据时算，设备停发，这个 function 和时间轴都停。\n"
                             "持续生成：没有设备数据时按采样率自己出数。\n"
                             "工作台上只要有一个 function 持续生成，共用的时间轴就会一直往前走。"));
    // 内置运算的运行方式由信号源定、改不了：不显示下拉框，直接写一行字
    m_runModeText = new QLabel(this);
    m_runModeText->setObjectName(QStringLiteral("functionRunModeText"));
    m_runModeHint = new QLabel(this);
    m_runModeHint->setProperty("role", "hint");
    m_runModeHint->setWordWrap(true);
    HelpText::attach(m_runModeHint);
    connect(m_runMode, &QComboBox::activated, this, [this](int index) {
        m_manualRunMode = index;
        updateRunMode();
        changed();
    });

    // 计算频率：跟随输入时不一定每来一帧都算，可以每隔几帧，或者每隔一段时间(按数据的时间)算一次。
    // 没算的帧输出沿用上一次的值
    m_pace = new QComboBox(this);
    m_pace->setObjectName(QStringLiteral("functionPace"));
    m_pace->addItem(tr("每帧计算"), 0);
    m_pace->addItem(tr("按帧间隔计算"), 1);
    m_pace->addItem(tr("按时间间隔计算"), 2);
    m_paceValue = new QSpinBox(this);
    m_paceValue->setObjectName(QStringLiteral("functionPaceValue"));
    m_pace->setToolTip(tr("数据速率较高且无需逐帧计算时(例如仅需每秒查看一次平均值)，间隔计算可显著降低计算量。\n"
                          "按时间间隔时使用数据自身的时间(回放、打开 CSV 时同样适用)，而非电脑的当前时钟。\n"
                          "未计算的帧沿用上一次的输出值，波形呈阶梯状"));
    m_paceValue->setToolTip(m_pace->toolTip());
    auto updatePace = [this] {
        const int mode = m_pace->currentData().toInt();
        m_paceValue->setVisible(mode != 0);
        if (mode == 1) {
            m_paceValue->setRange(2, FunctionDefinition::kMaxEveryFrames);
            m_paceValue->setSuffix(tr(" 帧"));
            m_paceValue->setPrefix(tr("每 "));
        } else if (mode == 2) {
            m_paceValue->setRange(1, FunctionDefinition::kMaxEveryMs);
            m_paceValue->setSuffix(tr(" ms"));
            m_paceValue->setPrefix(tr("每 "));
        }
    };
    connect(m_pace, &QComboBox::activated, this, [this, updatePace](int) {
        // 换了方式给个合适的初值
        const int mode = m_pace->currentData().toInt();
        updatePace();
        m_paceValue->setValue(mode == 1 ? 10 : 100);
    });
    m_paceRow = new QWidget(this);
    auto *paceLayout = new QHBoxLayout(m_paceRow);
    paceLayout->setContentsMargins(0, 0, 0, 0);
    paceLayout->addWidget(m_pace, 1);
    paceLayout->addWidget(m_paceValue, 1);
    updatePace();

    // 采样率：插件持续生成时没有设备数据，按这个速度自己出数
    m_sampleRate = new QSpinBox(this);
    m_sampleRate->setObjectName(QStringLiteral("functionSampleRate"));
    m_sampleRate->setRange(1, 10000);
    m_sampleRate->setSuffix(QStringLiteral(" Hz"));
    m_sampleRate->setValue(1000);
    m_sampleRate->setToolTip(tr("持续生成时每秒计算的次数"));

    m_pages = new QStackedWidget(this);
    auto *graphScroll = new QScrollArea(this);
    graphScroll->setWidgetResizable(true);
    graphScroll->setFrameShape(QFrame::NoFrame);
    graphScroll->setWidget(m_graph);
    m_pages->addWidget(graphScroll);
    m_pages->addWidget(buildPluginPage());

    // 读现有定义
    QString initialError;
    QString retiredCode;
    if (m_index >= 0) {
        const FunctionDefinition existing = functions->definition(index);
        m_name->setText(existing.name);
        m_sampleRate->setValue(existing.sampleRate);
        m_manualRunMode = qMax(0, m_runMode->findData(int(existing.runMode)));
        const int pace = existing.everyMs > 0 ? 2 : existing.everyFrames > 1 ? 1 : 0;
        m_pace->setCurrentIndex(m_pace->findData(pace));
        updatePace();
        if (pace == 1)
            m_paceValue->setValue(existing.everyFrames);
        else if (pace == 2)
            m_paceValue->setValue(existing.everyMs);
        initialError = functions->functionError(index);
        if (!existing.outputs.isEmpty()) {
            m_unit->setText(existing.outputs.first().unit);
            m_color = existing.outputs.first().color;
        }
        if (existing.kind == FunctionDefinition::Kind::Plugin) {
            m_kind->setCurrentIndex(m_kind->findData(int(FunctionDefinition::Kind::Plugin)));
            if (m_plugin->findData(existing.pluginType) < 0)  // 没装的插件也显示出来，不丢配置
                m_plugin->addItem(tr("%1（未安装）").arg(existing.pluginType), existing.pluginType);
            m_plugin->setCurrentIndex(m_plugin->findData(existing.pluginType));
            m_pluginParams->setPlainText(existing.pluginParams.isEmpty()
                                             ? QString()
                                             : QString::fromUtf8(QJsonDocument(existing.pluginParams).toJson(QJsonDocument::Indented)).trimmed());
            for (const QString &input : existing.pluginInputs)
                addInputRow(input);
            for (const FunctionOutput &output : existing.outputs)
                addOutputRow(output.name, output.unit);
            m_graph->resetToDefault();
        } else if (existing.kind == FunctionDefinition::Kind::Graph) {
            m_graph->setGraph(existing.graph);
        } else {
            retiredCode = existing.code;
            m_graph->resetToDefault();
            initialError.clear();  // 下面单独说明
        }
    } else {
        m_name->setText(QStringLiteral("function"));
        m_graph->resetToDefault();
    }
    if (m_inputs->rowCount() == 0)
        addInputRow();
    if (m_outputs->rowCount() == 0)
        addOutputRow(m_name->text().trimmed(), m_unit->text().trimmed());

    m_check = new QLabel(this);
    m_check->setObjectName(QStringLiteral("functionCheck"));
    m_check->setProperty("role", "hint");
    m_check->setWordWrap(true);
    m_check->setTextFormat(Qt::PlainText);

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("scriptError"));
    m_error->setTextFormat(Qt::PlainText);
    m_error->setWordWrap(true);
    m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    if (m_index >= 0) {
        QPushButton *remove = buttons->addButton(tr("删除 function"), QDialogButtonBox::DestructiveRole);
        connect(remove, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, tr("删除 function"),
                                      tr("确定删除「%1」以及它的输出通道吗？").arg(m_name->text()))
                != QMessageBox::Yes)
                return;
            QString error;
            if (!removeTarget(&error))
                QMessageBox::warning(this, tr("删除 function"), error);
            else
                accept();
        });
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        QString error;
        if (!save(&error)) {
            showError(error);
            return;
        }
        accept();
    });

    m_runModeRow = new QWidget(this);
    auto *runModeLayout = new QHBoxLayout(m_runModeRow);
    runModeLayout->setContentsMargins(0, 0, 0, 0);
    runModeLayout->addWidget(m_runMode, 1);
    runModeLayout->addWidget(m_runModeText, 1);

    m_form = new QFormLayout;
    m_form->addRow(tr("名称"), m_name);
    m_form->addRow(tr("类型"), m_kind);
    m_form->addRow(tr("单位"), m_unit);
    m_form->addRow(tr("运行方式"), m_runModeRow);
    m_form->addRow(QString(), m_runModeHint);
    m_form->addRow(tr("计算频率"), m_paceRow);
    m_form->addRow(tr("采样率"), m_sampleRate);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(m_form);
    if (!retiredCode.isEmpty()) {
        // 以前用脚本 / 公式写的：原代码只读显示，照着改成内置运算或插件
        auto *notice = new QLabel(tr("此 function 使用已停用的脚本 / 公式编写，无法运行。请参照下方原代码，"
                                     "改为内置运算或 C++ 插件后保存。"), this);
        notice->setObjectName(QStringLiteral("functionRetiredNotice"));
        notice->setWordWrap(true);
        notice->setProperty("error", true);
        auto *old = new QPlainTextEdit(retiredCode, this);
        old->setObjectName(QStringLiteral("functionRetiredCode"));
        old->setReadOnly(true);
        old->setMaximumHeight(140);
        layout->addWidget(notice);
        layout->addWidget(old);
    }
    layout->addWidget(m_pages, 3);
    layout->addWidget(m_check);
    layout->addWidget(buildTrial());
    layout->addWidget(m_error);
    layout->addWidget(buttons);

    connect(m_kind, &QComboBox::activated, this, [this](int) {
        updateKind();
        changed();
    });
    connect(m_graph, &VirtualChannelGraphEditor::graphChanged, this, [this] {
        updateRunMode();
        changed();
    });
    connect(m_name, &QLineEdit::textChanged, this, &FunctionDialog::changed);
    connect(m_unit, &QLineEdit::textChanged, this, &FunctionDialog::changed);

    updateKind();
    refreshTrialInputs();
    if (!initialError.isEmpty())
        showError(initialError);
    checkDefinition();
}

FunctionDialog::~FunctionDialog() = default;

// 插件页：插件、参数、输入、输出
QWidget *FunctionDialog::buildPluginPage()
{
    auto *page = new QWidget(this);
    m_plugin = new QComboBox(page);
    m_plugin->setObjectName(QStringLiteral("functionPlugin"));
    m_pluginHint = new QLabel(page);
    m_pluginHint->setProperty("role", "hint");
    m_pluginHint->setWordWrap(true);
    m_pluginHint->setTextFormat(Qt::PlainText);
    HelpText::attach(m_pluginHint);
    refreshPlugins();
    connect(m_plugin, &QComboBox::currentIndexChanged, this, [this] {
        const VelixProcessorPlugin *plugin = PluginRegistry::processor(m_plugin->currentData().toString());
        m_pluginHint->setText(plugin ? plugin->description() : QString());
        m_pluginHint->setVisible(plugin && !plugin->description().isEmpty());
        changed();
    });

    m_pluginParams = new QPlainTextEdit(page);
    m_pluginParams->setObjectName(QStringLiteral("functionPluginParams"));
    m_pluginParams->setPlaceholderText(QStringLiteral("{\"gain\": 2}"));
    m_pluginParams->setToolTip(tr("创建插件时传入的参数(JSON 对象)，可填写的项见插件说明；无参数时留空"));
    m_pluginParams->setMaximumHeight(90);
    connect(m_pluginParams, &QPlainTextEdit::textChanged, this, &FunctionDialog::changed);

    // 输入：每行一项，按顺序交给插件
    m_inputs = new QTableWidget(0, 1, page);
    m_inputs->setObjectName(QStringLiteral("functionPluginInputs"));
    m_inputs->setHorizontalHeaderLabels({tr("输入(通道名、常数或 ${变量})")});
    m_inputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_inputs->verticalHeader()->hide();
    m_inputs->setMinimumHeight(100);
    auto *addInput = new QPushButton(tr("＋ 输入"), page);
    auto *removeInput = new QPushButton(tr("－ 删除选中"), page);
    connect(addInput, &QPushButton::clicked, this, [this] {
        addInputRow();
        changed();
    });
    connect(removeInput, &QPushButton::clicked, this, [this] {
        if (m_inputs->currentRow() >= 0)
            m_inputs->removeRow(m_inputs->currentRow());
        changed();
    });

    // 输出：插件按顺序返回的每个数各是一个通道
    m_outputs = new QTableWidget(0, 2, page);
    m_outputs->setObjectName(QStringLiteral("functionPluginOutputs"));
    m_outputs->setHorizontalHeaderLabels({tr("通道名"), tr("单位")});
    m_outputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_outputs->verticalHeader()->hide();
    m_outputs->setMinimumHeight(100);
    connect(m_outputs, &QTableWidget::itemChanged, this, &FunctionDialog::changed);
    auto *addOutput = new QPushButton(tr("＋ 输出"), page);
    auto *removeOutput = new QPushButton(tr("－ 删除选中"), page);
    connect(addOutput, &QPushButton::clicked, this, [this] {
        addOutputRow(QStringLiteral("%1%2").arg(m_name->text().trimmed()).arg(m_outputs->rowCount() + 1));
        changed();
    });
    connect(removeOutput, &QPushButton::clicked, this, [this] {
        if (m_outputs->currentRow() >= 0 && m_outputs->rowCount() > 1)
            m_outputs->removeRow(m_outputs->currentRow());
        changed();
    });

    auto buttonRow = [](QPushButton *a, QPushButton *b) {
        auto *row = new QHBoxLayout;
        row->addWidget(a);
        row->addWidget(b);
        row->addStretch();
        return row;
    };
    auto *columns = new QHBoxLayout;
    auto *inputColumn = new QVBoxLayout;
    inputColumn->addWidget(m_inputs, 1);
    inputColumn->addLayout(buttonRow(addInput, removeInput));
    auto *outputColumn = new QVBoxLayout;
    outputColumn->addWidget(m_outputs, 1);
    outputColumn->addLayout(buttonRow(addOutput, removeOutput));
    columns->addLayout(inputColumn, 1);
    columns->addLayout(outputColumn, 1);

    auto *form = new QFormLayout;
    form->addRow(tr("插件"), m_plugin);
    form->addRow(QString(), m_pluginHint);
    form->addRow(tr("参数"), m_pluginParams);

    auto *hint = new QLabel(tr("每帧按顺序把输入交给插件，插件返回的第 1、2、3… 个数依次写入各输出通道。"
                               "信号处理插件以 .vxplugin 安装，可使用插件模板以 C++ 编写。"), page);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->addLayout(form);
    layout->addLayout(columns, 1);
    layout->addWidget(hint);
    return page;
}

void FunctionDialog::refreshPlugins()
{
    const QSignalBlocker blocker(m_plugin);
    m_plugin->clear();
    for (const VelixProcessorPlugin *plugin : PluginRegistry::processors())
        m_plugin->addItem(QStringLiteral("%1(%2)").arg(plugin->name(), plugin->type()), plugin->type());
    if (m_plugin->count() == 0) {
        m_plugin->setPlaceholderText(tr("尚未安装信号处理插件"));
        m_pluginHint->setText(tr("尚未安装信号处理插件。可在插件管理中安装 .vxplugin，或使用插件模板以 C++ 编写。"));
    } else {
        const VelixProcessorPlugin *plugin = PluginRegistry::processor(m_plugin->currentData().toString());
        m_pluginHint->setText(plugin ? plugin->description() : QString());
    }
    m_pluginHint->setVisible(!m_pluginHint->text().isEmpty());
}

// 测试：用到的通道各填一个值，点一下算一次；滤波等状态跨次保留(看怎么收敛)，「重置状态」清掉
QWidget *FunctionDialog::buildTrial()
{
    auto *trial = new QWidget(this);
    m_trialInputs = new QTableWidget(0, 2, trial);
    m_trialInputs->setObjectName(QStringLiteral("functionTryInputs"));
    m_trialInputs->setHorizontalHeaderLabels({tr("输入通道"), tr("值")});
    m_trialInputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_trialInputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_trialInputs->verticalHeader()->hide();
    m_trialInputs->setMaximumHeight(110);
    auto *tryButton = new QPushButton(tr("测试"), trial);
    tryButton->setObjectName(QStringLiteral("functionTry"));
    tryButton->setToolTip(tr("用左侧填写的输入值计算一次，查看输出。连续点击时滤波等状态会继续累积"));
    auto *resetButton = new QPushButton(tr("重置状态"), trial);
    resetButton->setObjectName(QStringLiteral("functionTryReset"));
    resetButton->setToolTip(tr("清除滤波等状态，下一次从第 1 次开始计算"));
    connect(tryButton, &QPushButton::clicked, this, &FunctionDialog::runTrial);
    connect(resetButton, &QPushButton::clicked, this, &FunctionDialog::resetTrial);
    m_trialResult = new QLabel(trial);
    m_trialResult->setObjectName(QStringLiteral("functionTryResult"));
    m_trialResult->setProperty("role", "hint");
    m_trialResult->setWordWrap(true);
    m_trialResult->setTextFormat(Qt::PlainText);
    m_trialResult->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *trialButtons = new QVBoxLayout;
    trialButtons->addWidget(tryButton);
    trialButtons->addWidget(resetButton);
    trialButtons->addStretch();
    auto *trialRow = new QHBoxLayout;
    trialRow->setContentsMargins(0, 0, 0, 0);
    trialRow->addWidget(m_trialInputs, 1);
    trialRow->addLayout(trialButtons);
    auto *trialLayout = new QVBoxLayout(trial);
    trialLayout->setContentsMargins(0, 0, 0, 0);
    trialLayout->addLayout(trialRow);
    trialLayout->addWidget(m_trialResult);
    return trial;
}

void FunctionDialog::addInputRow(const QString &text)
{
    const int row = m_inputs->rowCount();
    m_inputs->insertRow(row);
    auto *box = new QComboBox(m_inputs);
    box->setEditable(true);
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            if (!m_store->channel(i).virtualChannel)
                box->addItem(m_store->channel(i).name);
        }
    }
    box->setCurrentText(text);
    connect(box, &QComboBox::currentTextChanged, this, &FunctionDialog::changed);
    m_inputs->setCellWidget(row, 0, box);
}

void FunctionDialog::addOutputRow(const QString &name, const QString &unit)
{
    const QSignalBlocker blocker(m_outputs);
    const int row = m_outputs->rowCount();
    m_outputs->insertRow(row);
    m_outputs->setItem(row, 0, new QTableWidgetItem(name));
    m_outputs->setItem(row, 1, new QTableWidgetItem(unit));
}

FunctionDefinition::Kind FunctionDialog::currentKind() const
{
    return FunctionDefinition::Kind(m_kind->currentData().toInt());
}

void FunctionDialog::updateKind()
{
    const bool plugin = currentKind() == FunctionDefinition::Kind::Plugin;
    m_pages->setCurrentIndex(plugin ? 1 : 0);
    m_form->setRowVisible(m_unit, !plugin);  // 插件的单位在输出表里填
    updateRunMode();
}

void FunctionDialog::changed()
{
    m_checkTimer->start();
}

void FunctionDialog::checkDefinition()
{
    FunctionDefinition def;
    QString error;
    if (buildDefinition(&def, &error))
        FunctionScript::check(def, &error);
    m_check->setText(error.isEmpty() ? tr("✓ 配置正确") : error);
    setError(m_check, !error.isEmpty());
}

void FunctionDialog::refreshTrialInputs()
{
    FunctionDefinition def;
    QStringList names;
    if (buildDefinition(&def, nullptr))
        names = FunctionScript::referencedChannels(def);
    QHash<QString, QString> entered;
    QStringList current;
    for (int row = 0; row < m_trialInputs->rowCount(); ++row) {
        const QString name = m_trialInputs->item(row, 0) ? m_trialInputs->item(row, 0)->text() : QString();
        current << name;
        if (m_trialInputs->item(row, 1))
            entered.insert(name, m_trialInputs->item(row, 1)->text());
    }
    if (current == names)
        return;
    m_trialInputs->setRowCount(0);
    for (const QString &name : names) {
        QString value = entered.value(name);
        if (value.isEmpty()) {  // 新出现的输入：先填这个通道现在的值，没有就 0
            const int channel = m_store ? m_store->findChannel(name) : -1;
            const float latest = channel >= 0 ? m_store->latestValue(channel) : NAN;
            value = std::isfinite(latest) ? QString::number(latest, 'g', 6) : QStringLiteral("0");
        }
        const int row = m_trialInputs->rowCount();
        m_trialInputs->insertRow(row);
        auto *nameItem = new QTableWidgetItem(name);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        m_trialInputs->setItem(row, 0, nameItem);
        m_trialInputs->setItem(row, 1, new QTableWidgetItem(value));
    }
}

void FunctionDialog::resetTrial()
{
    m_trialScript.reset();
    m_trialKey.clear();
    m_trialRuns = 0;
    m_trialResult->setText(QString());
}

void FunctionDialog::runTrial()
{
    auto fail = [this](const QString &message) {
        m_trialResult->setText(message);
        setError(m_trialResult, true);
    };
    FunctionDefinition def;
    QString error;
    if (!buildDefinition(&def, &error))
        return fail(error);
    def.id.clear();  // 新建时 id 按时间生成，每次都不一样；只看运算和输出变没变
    const QString key = QString::fromUtf8(QJsonDocument(def.toJson()).toJson(QJsonDocument::Compact));
    if (!m_trialScript || key != m_trialKey) {
        resetTrial();
        m_trialScript = std::make_unique<FunctionScript>();
        if (!m_trialScript->compile(def, &error)) {
            m_trialScript.reset();
            return fail(error);
        }
        m_trialKey = key;
    }
    QHash<QString, double> inputs;
    for (int row = 0; row < m_trialInputs->rowCount(); ++row) {
        const QString name = m_trialInputs->item(row, 0) ? m_trialInputs->item(row, 0)->text() : QString();
        const QString text = m_trialInputs->item(row, 1) ? m_trialInputs->item(row, 1)->text().trimmed() : QString();
        bool ok = false;
        const double value = text.toDouble(&ok);
        if (!ok)
            return fail(tr("「%1」的值不是有效数值：%2").arg(name, text));
        inputs.insert(name, value);
    }
    QList<double> outputs;
    m_trialScript->tryOnce(m_trialRuns, inputs, &outputs);
    ++m_trialRuns;
    QStringList parts;
    for (int i = 0; i < def.outputs.size(); ++i) {
        const FunctionOutput &output = def.outputs.at(i);
        const double value = outputs.value(i, NAN);
        const QString number = std::isfinite(value) ? QString::number(value, 'g', 8) : tr("无数值");
        parts << QStringLiteral("%1 = %2%3").arg(output.name.isEmpty() ? output.key : output.name, number,
                                                 std::isfinite(value) && !output.unit.isEmpty() ? QStringLiteral(" ") + output.unit
                                                                                               : QString());
    }
    m_trialResult->setText(tr("第 %1 次：%2").arg(m_trialRuns).arg(parts.join(tr("，"))));
    setError(m_trialResult, false);
}

void FunctionDialog::updateRunMode()
{
    const bool graph = currentKind() == FunctionDefinition::Kind::Graph;
    if (graph)
        m_runMode->setCurrentIndex(m_runMode->findData(int(FunctionDefinition::runModeFor(m_graph->graph()))));
    else
        m_runMode->setCurrentIndex(m_manualRunMode);
    m_runMode->setVisible(!graph);
    m_runModeText->setText(tr("%1（由信号源决定）").arg(m_runMode->currentText()));
    m_runModeText->setVisible(graph);
    const bool generate = m_runMode->currentData().toInt() == int(FunctionDefinition::RunMode::Generate);
    QString hint = generate ? tr("没有设备数据时按采样率自己出数；只要有一个 function 持续生成，时间轴就会一直走。")
                            : tr("只在收到设备数据时算；设备停发，这个 function 和时间轴都停。");
    if (graph)
        hint = tr("内置运算按信号源决定：实际通道跟随输入，其他信号源持续生成。") + hint;
    m_runModeHint->setText(hint);
    // 计算频率只对跟随输入有用；采样率只对持续生成的插件有用(内置运算在图形里设)
    m_form->setRowVisible(m_paceRow, !generate);
    m_form->setRowVisible(m_sampleRate, generate && !graph);
}

void FunctionDialog::showError(const QString &error)
{
    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
}

bool FunctionDialog::removeTarget(QString *error)
{
    return m_index >= 0 && m_functions->removeFunction(m_index, error);
}

bool FunctionDialog::save(QString *error)
{
    if (!m_functions) {
        *error = tr("没有可用的 function 引擎");
        return false;
    }
    FunctionDefinition def;
    if (!buildDefinition(&def, error))
        return false;
    return m_index >= 0 ? m_functions->updateFunction(m_index, def, error)
                        : m_functions->addFunction(def, error);
}

bool FunctionDialog::buildDefinition(FunctionDefinition *out, QString *error) const
{
    QString ignored;
    if (!error)
        error = &ignored;
    const QString name = m_name->text().trimmed();
    if (name.isEmpty()) {
        *error = tr("名称不能为空");
        return false;
    }
    FunctionDefinition def;
    if (m_index >= 0 && m_functions)
        def = m_functions->definition(m_index);  // 沿用 id、颜色等
    else
        def.id = QStringLiteral("function-%1").arg(QDateTime::currentMSecsSinceEpoch());
    const QList<FunctionOutput> previous = def.outputs;
    auto colorFor = [&](const QString &key, int row) {
        for (const FunctionOutput &output : previous)
            if (output.key == key && output.color.isValid())
                return output.color;
        return row == 0 ? m_color : QColor(kDefaultColor);
    };
    def.name = name;
    def.kind = currentKind();
    def.code.clear();
    def.graph = {};
    def.pluginType.clear();
    def.pluginParams = {};
    def.pluginInputs.clear();
    def.outputs.clear();
    const int pace = m_pace->currentData().toInt();
    def.everyFrames = pace == 1 ? m_paceValue->value() : 1;
    def.everyMs = pace == 2 ? m_paceValue->value() : 0;

    if (def.kind == FunctionDefinition::Kind::Graph) {
        def.graph = m_graph->graph();
        def.runMode = FunctionDefinition::runModeFor(def.graph);
        def.sampleRate = qBound(1, def.graph.value(QStringLiteral("sampleRate")).toInt(1000), 10000);
        FunctionOutput output;
        output.key = FunctionDefinition::outputKey(0);
        output.name = name;
        output.unit = m_unit->text().trimmed();
        output.color = colorFor(output.key, 0);
        def.outputs.append(output);
    } else {
        def.runMode = FunctionDefinition::RunMode(m_runMode->currentData().toInt());
        def.sampleRate = m_sampleRate->value();
        def.pluginType = m_plugin->currentData().toString();
        const QString params = m_pluginParams->toPlainText().trimmed();
        if (!params.isEmpty()) {
            QJsonParseError parseError;
            const QJsonDocument document = QJsonDocument::fromJson(params.toUtf8(), &parseError);
            if (!document.isObject()) {
                *error = tr("插件参数不是有效的 JSON 对象");
                return false;
            }
            def.pluginParams = document.object();
        }
        for (int row = 0; row < m_inputs->rowCount(); ++row) {
            const auto *box = qobject_cast<QComboBox *>(m_inputs->cellWidget(row, 0));
            const QString text = box ? box->currentText().trimmed() : QString();
            if (!text.isEmpty())
                def.pluginInputs.append(text);
        }
        for (int row = 0; row < m_outputs->rowCount(); ++row) {
            const QTableWidgetItem *outName = m_outputs->item(row, 0);
            const QTableWidgetItem *unit = m_outputs->item(row, 1);
            FunctionOutput output;
            output.key = FunctionDefinition::outputKey(row);
            output.name = outName && !outName->text().trimmed().isEmpty() ? outName->text().trimmed()
                                                                         : QStringLiteral("%1%2").arg(name).arg(row + 1);
            output.unit = unit ? unit->text().trimmed() : QString();
            output.color = colorFor(output.key, row);
            def.outputs.append(output);
        }
        if (def.outputs.isEmpty()) {
            *error = tr("至少需要一路输出");
            return false;
        }
    }
    *out = def;
    return true;
}

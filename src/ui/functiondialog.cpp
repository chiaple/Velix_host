#include "ui/functiondialog.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QTimer>
#include <QToolButton>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBlock>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/formula.h"
#include "data/functionscript.h"
#include "ui/codeeditor.h"
#include "ui/virtualchannelgrapheditor.h"
#include "ui/helptext.h"

namespace {
const QString kDefaultColor = QStringLiteral("#3b82f6");
}

FunctionDialog::FunctionDialog(ChannelStore *store, FunctionManager *functions, int index, QWidget *parent)
    : QDialog(parent)
    , m_store(store)
    , m_functions(functions)
    , m_index(functions && index >= 0 && index < functions->functionCount() ? index : -1)
    , m_color(kDefaultColor)
{
    setWindowTitle(m_index < 0 ? tr("新增 function") : tr("编辑 function"));
    resize(780, 860);

    m_name = new QLineEdit(this);
    m_unit = new QLineEdit(this);
    m_code = new CodeEditor(this);
    m_code->setMinimumSize(520, 160);
    m_graph = new VirtualChannelGraphEditor(store, this);

    m_runMode = new QComboBox(this);
    m_runMode->setObjectName(QStringLiteral("functionRunMode"));
    m_runMode->addItem(tr("跟随输入"), int(FunctionDefinition::RunMode::FollowInput));
    m_runMode->addItem(tr("持续生成"), int(FunctionDefinition::RunMode::Generate));
    m_runMode->setToolTip(tr("跟随输入：只在收到设备数据时算，设备停发，这个 function 和时间轴都停。\n"
                             "持续生成：没有设备数据时按采样率自己出数。\n"
                             "工作台上只要有一个 function 持续生成，共用的时间轴就会一直往前走。"));
    // 图形模式下运行方式由信号源定、改不了：不显示下拉框，直接写一行字
    m_runModeText = new QLabel(this);
    m_runModeText->setObjectName(QStringLiteral("functionRunModeText"));
    m_runModeHint = new QLabel(this);
    m_runModeHint->setProperty("role", "hint");
    m_runModeHint->setWordWrap(true);
    HelpText::attach(m_runModeHint);
    connect(m_runMode, &QComboBox::activated, this, [this](int index) {
        m_manualRunMode = index;
        updateRunMode();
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

    // 采样率：持续生成时没有设备数据，按这个速度自己出数
    m_sampleRate = new QSpinBox(this);
    m_sampleRate->setObjectName(QStringLiteral("functionSampleRate"));
    m_sampleRate->setRange(1, 10000);
    m_sampleRate->setSuffix(QStringLiteral(" Hz"));
    m_sampleRate->setValue(1000);
    m_sampleRate->setToolTip(tr("持续生成时每秒计算的次数"));

    m_multiButton = new QPushButton(tr("＋ 多路输出"), this);
    m_multiButton->setToolTip(tr("一组公式同时算出几个通道：每路输出在公式里写成「名字 = 公式」"));
    connect(m_multiButton, &QPushButton::clicked, this, [this] { setMultiOutput(true); });

    // 多路输出表：公式里的名字 → 通道名、单位
    m_outputsBox = new QWidget(this);
    m_outputs = new QTableWidget(0, 3, m_outputsBox);
    m_outputs->setHorizontalHeaderLabels({tr("公式中的名字"), tr("通道名"), tr("单位")});
    m_outputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_outputs->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_outputs->verticalHeader()->hide();
    m_outputs->setMinimumHeight(120);
    auto *addOutput = new QPushButton(tr("＋ 输出"), m_outputsBox);
    auto *removeOutput = new QPushButton(tr("－ 删除选中"), m_outputsBox);
    connect(addOutput, &QPushButton::clicked, this, [this] { addOutputRow(); });
    connect(removeOutput, &QPushButton::clicked, this, [this] {
        const int row = m_outputs->currentRow();
        if (row < 0)
            return;
        m_outputs->removeRow(row);
        if (m_outputs->rowCount() <= 1)
            setMultiOutput(false); // 只剩一路就回到普通模式
    });
    auto *outputButtons = new QHBoxLayout;
    outputButtons->addWidget(addOutput);
    outputButtons->addWidget(removeOutput);
    outputButtons->addStretch();
    auto *outputsLayout = new QVBoxLayout(m_outputsBox);
    outputsLayout->setContentsMargins(0, 0, 0, 0);
    outputsLayout->addWidget(new QLabel(tr("输出通道(公式中写成「名字 = 公式」)"), m_outputsBox));
    outputsLayout->addWidget(m_outputs, 1);
    outputsLayout->addLayout(outputButtons);

    // 读现有定义
    QString initialError;
    bool startMulti = false;
    if (m_index >= 0) {
        const FunctionDefinition existing = functions->definition(index);
        m_name->setText(existing.name);
        m_code->setPlainText(existing.code);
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
        if (existing.outputs.size() == 1) {
            m_unit->setText(existing.outputs.first().unit);
            m_color = existing.outputs.first().color;
        } else {
            for (const FunctionOutput &output : existing.outputs)
                addOutputRow(output.key, output.name, output.unit);
            startMulti = true;
        }
    } else {
        m_name->setText(QStringLiteral("function"));
        m_graph->resetToDefault();
        m_code->setPlainText(m_graph->code());
    }

    m_tabs = new QTabWidget(this);
    auto *graphScroll = new QScrollArea(this);
    graphScroll->setWidgetResizable(true);
    graphScroll->setFrameShape(QFrame::NoFrame);
    graphScroll->setWidget(m_graph);
    m_tabs->addTab(graphScroll, tr("图形"));
    m_tabs->addTab(buildCodePage(), tr("公式"));

    m_syncHint = new QLabel(this);
    m_syncHint->setProperty("role", "hint");
    m_syncHint->setWordWrap(true);
    HelpText::attach(m_syncHint);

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

    // 「＋ 多路输出」放在单位右边：点了以后名称、单位都改到下面的输出表里填
    m_unitRow = new QWidget(this);
    auto *unitLayout = new QHBoxLayout(m_unitRow);
    unitLayout->setContentsMargins(0, 0, 0, 0);
    unitLayout->addWidget(m_unit, 1);
    unitLayout->addWidget(m_multiButton);
    auto *runModeRow = new QWidget(this);
    auto *runModeLayout = new QHBoxLayout(runModeRow);
    runModeLayout->setContentsMargins(0, 0, 0, 0);
    runModeLayout->addWidget(m_runMode, 1);
    runModeLayout->addWidget(m_runModeText, 1);

    m_form = new QFormLayout;
    m_form->addRow(tr("名称"), m_name);
    m_form->addRow(tr("单位"), m_unitRow);
    m_form->addRow(tr("运行方式"), runModeRow);
    m_form->addRow(QString(), m_runModeHint);
    m_form->addRow(tr("计算频率"), m_paceRow);
    m_form->addRow(tr("采样率"), m_sampleRate);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(m_form);
    layout->addWidget(m_outputsBox, 1);
    layout->addWidget(m_tabs, 3);
    layout->addWidget(m_syncHint);
    layout->addWidget(m_error);
    layout->addWidget(buttons);

    // 图形改完生成代码；代码改完尝试反解析回图形。m_syncing 防止两边互相触发死循环
    connect(m_graph, &VirtualChannelGraphEditor::graphChanged, this, [this](const QString &generated) {
        if (m_syncing || !graphAvailable())
            return;
        m_syncing = true;
        m_code->setPlainText(generated);
        m_syncing = false;
        m_syncHint->setText(tr("图形和代码已同步。"));
        updateRunMode();
    });
    connect(m_code, &QPlainTextEdit::textChanged, this, [this] {
        m_checkTimer->start();
        refreshTrialInputs();
        if (!m_syncing)
            updateRunMode();
        if (m_syncing || !graphAvailable())
            return;
        m_syncing = true;
        const bool parsed = m_graph->applyCode(m_code->toPlainText());
        m_syncing = false;
        m_syncHint->setText(parsed ? tr("图形和代码已同步。")
                                   : tr("代码已手动修改：图形不会自动改它；再改图形会重新生成代码。"));
    });

    m_multi = !startMulti; // 让 setMultiOutput 一定刷新一次界面
    setMultiOutput(startMulti);
    updateRunMode();
    refreshTrialInputs();
    if (!initialError.isEmpty())
        showError(initialError);
    else
        checkCode();
}

FunctionDialog::~FunctionDialog() = default;

// 公式页：上面一行说明和「函数」「示例」，中间带行号的编辑框，下面检查结果和「测试」
QWidget *FunctionDialog::buildCodePage()
{
    auto *page = new QWidget(this);
    auto *examplesButton = new QToolButton(page);
    examplesButton->setObjectName(QStringLiteral("functionExamples"));
    examplesButton->setText(tr("示例"));
    examplesButton->setToolTip(tr("插入示例公式：单位换算、功率、滑动平均、低通滤波、Clarke / Park 变换"));
    examplesButton->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(examplesButton);
    for (const Example &example : examples()) {
        menu->addAction(example.title, this, [this, example] {
            if (m_code->document()->isModified() && !m_code->toPlainText().trimmed().isEmpty()
                && QMessageBox::question(this, tr("示例"), tr("是否用「%1」替换当前公式？").arg(example.title))
                       != QMessageBox::Yes)
                return;
            applyExample(example);
        });
    }
    examplesButton->setMenu(menu);

    // 「函数」：按类别列出内置函数，点一下在光标处插入写法
    auto *functionsButton = new QToolButton(page);
    functionsButton->setObjectName(QStringLiteral("functionHelp"));
    functionsButton->setText(tr("函数"));
    functionsButton->setToolTip(tr("插入内置函数：数学、滤波、窗口统计、频谱、信号发生"));
    functionsButton->setPopupMode(QToolButton::InstantPopup);
    auto *functionsMenu = new QMenu(functionsButton);
    QHash<QString, QMenu *> categories;
    for (const FormulaProgram::FunctionInfo &info : FormulaProgram::functionHelp()) {
        QMenu *&sub = categories[info.category];
        if (!sub)
            sub = functionsMenu->addMenu(info.category);
        QAction *action = sub->addAction(QStringLiteral("%1　%2").arg(info.signature, info.summary));
        connect(action, &QAction::triggered, this, [this, info] { m_code->insertPlainText(info.signature); });
    }
    functionsButton->setMenu(functionsMenu);

    auto *apiHint = new QLabel(tr("每行写「输出名 = 公式」，通道直接写名字(含空格时写成 [通道名])；t 为时间(秒)，var(\"变量\") 读取自动化变量。"
                                  "公式在软件内编译执行，不支持 JavaScript"), page);
    apiHint->setProperty("role", "hint");
    apiHint->setWordWrap(true);
    HelpText::attach(apiHint);
    auto *top = new QHBoxLayout;
    top->addWidget(apiHint, 1);
    top->addWidget(functionsButton, 0, Qt::AlignTop);
    top->addWidget(examplesButton, 0, Qt::AlignTop);

    m_check = new QLabel(page);
    m_check->setObjectName(QStringLiteral("functionCheck"));
    m_check->setProperty("role", "hint");
    m_check->setWordWrap(true);
    m_check->setTextFormat(Qt::PlainText);
    m_checkTimer = new QTimer(this);
    m_checkTimer->setSingleShot(true);
    m_checkTimer->setInterval(400);
    connect(m_checkTimer, &QTimer::timeout, this, &FunctionDialog::checkCode);

    // 测试：公式里用到的通道各填一个值，点一下算一次；滤波等状态跨次保留(看怎么收敛)，「重置状态」清掉
    auto *trial = new QWidget(page);
    m_trialInputs = new QTableWidget(0, 2, trial);
    m_trialInputs->setObjectName(QStringLiteral("functionTryInputs"));
    m_trialInputs->setHorizontalHeaderLabels({tr("输入通道"), tr("值")});
    m_trialInputs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_trialInputs->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_trialInputs->verticalHeader()->hide();
    m_trialInputs->setMaximumHeight(130);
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

    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->addLayout(top);
    layout->addWidget(m_code, 1);
    layout->addWidget(m_check);
    layout->addWidget(trial);
    return page;
}

void FunctionDialog::checkCode()
{
    FunctionDefinition def;
    QString error;
    int line = 0;
    if (buildDefinition(&def, nullptr))
        FunctionScript::check(def, &error, &line);
    m_code->setErrorLine(line);
    m_check->setText(error.isEmpty() ? tr("✓ 公式正确") : error);
    m_check->setProperty("error", !error.isEmpty());
    m_check->style()->unpolish(m_check);
    m_check->style()->polish(m_check);
}

void FunctionDialog::refreshTrialInputs()
{
    if (!m_trialInputs)
        return;
    const QStringList names = FunctionScript::referencedChannels(m_code->toPlainText());
    QHash<QString, QString> entered;
    for (int row = 0; row < m_trialInputs->rowCount(); ++row) {
        if (m_trialInputs->item(row, 0) && m_trialInputs->item(row, 1))
            entered.insert(m_trialInputs->item(row, 0)->text(), m_trialInputs->item(row, 1)->text());
    }
    QStringList current;
    for (int row = 0; row < m_trialInputs->rowCount(); ++row)
        current << (m_trialInputs->item(row, 0) ? m_trialInputs->item(row, 0)->text() : QString());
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
        m_trialResult->setProperty("error", true);
        m_trialResult->style()->unpolish(m_trialResult);
        m_trialResult->style()->polish(m_trialResult);
    };
    FunctionDefinition def;
    QString error;
    if (!buildDefinition(&def, &error))
        return fail(error);
    def.id.clear();  // 新建时 id 按时间生成，每次都不一样；只看代码和输出变没变
    const QString key = QString::fromUtf8(QJsonDocument(def.toJson()).toJson(QJsonDocument::Compact));
    if (!m_trialScript || key != m_trialKey) {
        resetTrial();
        m_trialScript = std::make_unique<FunctionScript>();
        if (!m_trialScript->compile(def, &error)) {
            m_trialScript.reset();
            m_code->setErrorLine(FunctionScript::errorLine(error));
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
            return fail(tr("「%1」的值不是数：%2").arg(name, text));
        inputs.insert(name, value);
    }
    QList<double> outputs;
    m_trialScript->tryOnce(m_trialRuns, inputs, &outputs);
    ++m_trialRuns;
    QStringList parts;
    for (int i = 0; i < def.outputs.size(); ++i) {
        const FunctionOutput &output = def.outputs.at(i);
        const double value = outputs.value(i, NAN);
        const QString number = std::isfinite(value) ? QString::number(value, 'g', 8) : tr("没有值");
        parts << QStringLiteral("%1 = %2%3").arg(output.name.isEmpty() ? output.key : output.name, number,
                                                 std::isfinite(value) && !output.unit.isEmpty() ? QStringLiteral(" ") + output.unit
                                                                                               : QString());
    }
    m_trialResult->setText(tr("第 %1 次：%2").arg(m_trialRuns).arg(parts.join(tr("，"))));
    m_trialResult->setProperty("error", false);
    m_trialResult->style()->unpolish(m_trialResult);
    m_trialResult->style()->polish(m_trialResult);
}

QList<FunctionDialog::Example> FunctionDialog::examples()
{
    auto one = [](const QString &key, const QString &name, const QString &unit) {
        FunctionOutput output;
        output.key = key;
        output.name = name;
        output.unit = unit;
        return output;
    };
    return {
        {tr("单位换算：转速 rpm → rad/s"),
         QStringLiteral("# 把转速从 rpm 换成 rad/s(通道名改成自己的)\n"
                        "Speed * 2 * pi / 60\n"),
         {one(QStringLiteral("value"), tr("角速度"), QStringLiteral("rad/s"))}},
        {tr("功率：电压 × 电流"),
         QStringLiteral("U * I\n"),
         {one(QStringLiteral("value"), tr("功率"), QStringLiteral("W"))}},
        {tr("滑动平均(最近 20 帧)"),
         QStringLiteral("# 最近 N 帧的平均值，N 越大越平滑、越滞后\n"
                        "avg(CH0, 20)\n"),
         {one(QStringLiteral("value"), tr("平均"), QString())}},
        {tr("低通滤波"),
         QStringLiteral("# 一阶低通，截止频率 10 Hz：越低越平滑\n"
                        "lowpass(CH0, 10)\n"),
         {one(QStringLiteral("value"), tr("低通"), QString())}},
        {tr("卡尔曼滤波"),
         QStringLiteral("# 一维卡尔曼：q 过程噪声(越大跟得越快)，r 测量噪声(越大越平滑)\n"
                        "kalman(CH0, 0.001, 0.1)\n"),
         {one(QStringLiteral("value"), tr("卡尔曼"), QString())}},
        {tr("主频(FFT)"),
         QStringLiteral("# 最近 1024 点的主频，单位 Hz\n"
                        "peakfreq(CH0, 1024)\n"),
         {one(QStringLiteral("value"), tr("主频"), QStringLiteral("Hz"))}},
        {tr("Clarke 变换：三相 → α / β"),
         QStringLiteral("# 等幅值 Clarke 变换。三相通道名改成自己的(测试数据里是 A相 / B相 / C相)\n"
                        "Ialpha = (2 * A相 - B相 - C相) / 3\n"
                        "Ibeta = (B相 - C相) / sqrt(3)\n"),
         {one(QStringLiteral("Ialpha"), QStringLiteral("Iα"), QStringLiteral("A")),
          one(QStringLiteral("Ibeta"), QStringLiteral("Iβ"), QStringLiteral("A"))}},
        {tr("Park 变换：α / β → d / q"),
         QStringLiteral("# Park 变换：用电角度 theta(弧度)把 α / β 转到随转子转的 d / q 轴。\n"
                        "# 角度是度数的话写 rad(theta)\n"
                        "c = cos(theta)\n"
                        "s = sin(theta)\n"
                        "Id = [Iα] * c + [Iβ] * s\n"
                        "Iq = -[Iα] * s + [Iβ] * c\n"),
         {one(QStringLiteral("Id"), QStringLiteral("Id"), QStringLiteral("A")),
          one(QStringLiteral("Iq"), QStringLiteral("Iq"), QStringLiteral("A"))}},
    };
}

void FunctionDialog::applyExample(const Example &example)
{
    if (example.outputs.size() > 1) {
        m_outputs->setRowCount(0);
        for (const FunctionOutput &output : example.outputs)
            addOutputRow(output.key, output.name, output.unit);
        setMultiOutput(true);
    } else {
        setMultiOutput(false);
        if (!example.outputs.isEmpty()) {
            m_name->setText(example.outputs.first().name);
            m_unit->setText(example.outputs.first().unit);
        }
    }
    m_code->setPlainText(example.code);
    m_tabs->setCurrentIndex(1);
    // 示例都是跟着设备数据算的
    m_manualRunMode = qMax(0, m_runMode->findData(int(FunctionDefinition::RunMode::FollowInput)));
    updateRunMode();
}

void FunctionDialog::updateRunMode()
{
    const QString source = m_multi ? QString() : FunctionDefinition::graphSource(m_code->toPlainText());
    const bool fromGraph = !source.isEmpty();
    if (fromGraph) {
        const auto mode = source == QLatin1String("channel") ? FunctionDefinition::RunMode::FollowInput
                                                             : FunctionDefinition::RunMode::Generate;
        m_runMode->setCurrentIndex(m_runMode->findData(int(mode)));
    } else {
        if (m_runModeFromGraph)  // 刚从图形代码改成手写：先沿用图形定的方式(比如正弦还是持续生成)
            m_manualRunMode = m_runMode->currentIndex();
        m_runMode->setCurrentIndex(m_manualRunMode);
    }
    m_runModeFromGraph = fromGraph;
    m_runMode->setEnabled(!fromGraph);
    m_runMode->setVisible(!fromGraph);
    m_runModeText->setText(tr("%1（由信号源决定）").arg(m_runMode->currentText()));
    m_runModeText->setVisible(fromGraph);
    const bool generate = m_runMode->currentData().toInt() == int(FunctionDefinition::RunMode::Generate);
    QString hint = generate ? tr("没有设备数据时按采样率自己出数；只要有一个 function 持续生成，时间轴就会一直走。")
                            : tr("只在收到设备数据时算；设备停发，这个 function 和时间轴都停。");
    if (fromGraph)
        hint = tr("图形模式按信号源决定：实际通道跟随输入，正弦 / 方波 / 三角 / 噪声 / 常数持续生成。") + hint;
    m_runModeHint->setText(hint);
    // 计算频率只对跟随输入有用；采样率只对持续生成有用(图形模式在图形里设)
    if (m_form) {
        m_form->setRowVisible(m_paceRow, !generate);
        m_form->setRowVisible(m_sampleRate, generate && !fromGraph);
    }
}

bool FunctionDialog::graphAvailable() const
{
    // 图形编辑只生成一路输出：只有一路输出时能用
    return !m_multi;
}

void FunctionDialog::setMultiOutput(bool multi)
{
    if (multi == m_multi)
        return;
    m_multi = multi;
    if (multi && m_outputs->rowCount() == 0) {
        addOutputRow(QStringLiteral("value"), m_name->text().trimmed(), m_unit->text().trimmed());
        addOutputRow(QStringLiteral("value2"), m_name->text().trimmed() + QStringLiteral("2"), QString());
    } else if (!multi && m_outputs->rowCount() > 0) {
        auto *name = m_outputs->item(0, 1);
        auto *unit = m_outputs->item(0, 2);
        if (name && !name->text().trimmed().isEmpty())
            m_name->setText(name->text().trimmed());
        m_unit->setText(unit ? unit->text().trimmed() : QString());
        m_outputs->setRowCount(0);
    }

    m_form->setRowVisible(m_unitRow, !multi);
    m_multiButton->setVisible(!multi);
    m_outputsBox->setVisible(multi);

    const bool graph = graphAvailable();
    m_tabs->setTabEnabled(0, graph);
    bool recognized = false;
    if (graph) {
        m_syncing = true;
        recognized = m_graph->applyCode(m_code->toPlainText());
        m_syncing = false;
    }
    m_tabs->setCurrentIndex(recognized ? 0 : 1);
    if (multi)
        m_syncHint->setText(tr("多路输出：每路输出写一行「名字 = 公式」，名字对应上方输出表，例如 "
                               "value = x 与 value2 = x * 2"));
    else if (!graph)
        m_syncHint->setText(tr("只有一路输出时可以只写一个公式，结果即为该通道的值。"));
    else
        m_syncHint->setText(recognized ? tr("修改图形会生成公式；手写的公式保留在公式页。")
                                       : tr("当前是手写的公式。修改图形会重新生成并替换公式。"));
}

void FunctionDialog::showError(const QString &error)
{
    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
    if (error.isEmpty())
        return;
    m_tabs->setCurrentIndex(1); // 图形生成的公式出错时也直接显示出错位置
    const int line = FunctionScript::errorLine(error);
    m_code->setErrorLine(line);
    const auto block = m_code->document()->findBlockByNumber(line - 1);
    if (line > 0 && block.isValid())
        m_code->setTextCursor(QTextCursor(block));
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
    const QString name = m_name->text().trimmed();
    const QString code = m_code->toPlainText();
    QString ignored;
    if (!error)
        error = &ignored;
    FunctionDefinition def;
    if (name.isEmpty()) {
        *error = tr("名称不能为空");
        return false;
    }
    if (m_index >= 0 && m_functions)
        def = m_functions->definition(m_index); // 沿用 id、颜色、采样率等
    else
        def.id = QStringLiteral("function-%1").arg(QDateTime::currentMSecsSinceEpoch());
    const QList<FunctionOutput> previous = def.outputs;
    auto colorFor = [&](const QString &key, int row) {
        for (const FunctionOutput &output : previous)
            if (output.key == key)
                return output.color;
        return row == 0 ? m_color : QColor(kDefaultColor);
    };
    def.name = name;
    def.code = code;
    def.runMode = FunctionDefinition::RunMode(m_runMode->currentData().toInt());
    def.legacyJavaScript = false;  // 从编辑窗口保存的都是公式
    const QJsonObject graph = m_multi ? QJsonObject() : FunctionDefinition::graphOf(code);
    def.sampleRate = graph.contains(QStringLiteral("sampleRate"))
                         ? qBound(1, graph.value(QStringLiteral("sampleRate")).toInt(), 10000)
                         : m_sampleRate->value();
    const int pace = m_pace->currentData().toInt();
    def.everyFrames = pace == 1 ? m_paceValue->value() : 1;
    def.everyMs = pace == 2 ? m_paceValue->value() : 0;
    def.outputs.clear();
    if (m_multi) {
        for (int row = 0; row < m_outputs->rowCount(); ++row) {
            auto *key = m_outputs->item(row, 0);
            auto *outName = m_outputs->item(row, 1);
            auto *unit = m_outputs->item(row, 2);
            if (!key || key->text().trimmed().isEmpty())
                continue;
            FunctionOutput output;
            output.key = key->text().trimmed();
            output.name = outName && !outName->text().trimmed().isEmpty() ? outName->text().trimmed()
                                                                         : output.key;
            output.unit = unit ? unit->text().trimmed() : QString();
            output.color = colorFor(output.key, row);
            def.outputs.append(output);
        }
        if (def.outputs.isEmpty()) {
            *error = tr("至少需要一路输出(请填写公式中的名字)");
            return false;
        }
    } else {
        // 一路输出：通道名就是 function 的名称，只写一个公式即可
        FunctionOutput output;
        output.key = previous.isEmpty() ? QStringLiteral("value") : previous.first().key;
        output.name = name;
        output.unit = m_unit->text().trimmed();
        output.color = previous.isEmpty() ? m_color : previous.first().color;
        def.outputs.append(output);
    }
    *out = def;
    return true;
}

void FunctionDialog::addOutputRow(const QString &key, const QString &name, const QString &unit)
{
    const int row = m_outputs->rowCount();
    m_outputs->insertRow(row);
    m_outputs->setItem(row, 0, new QTableWidgetItem(key));
    m_outputs->setItem(row, 1, new QTableWidgetItem(name));
    m_outputs->setItem(row, 2, new QTableWidgetItem(unit));
}

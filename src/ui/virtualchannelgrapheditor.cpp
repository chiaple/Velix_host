#include "ui/virtualchannelgrapheditor.h"

#include <QCryptographicHash>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>
#include <QSignalBlocker>

#include "data/channelstore.h"
#include "ui/theme.h"

namespace {
constexpr char kGraphPrefix[] = "// velix-graph: ";
constexpr char kHashPrefix[] = "// velix-graph-hash: ";

QString escapeJs(const QString &text)
{
    QString escaped = text;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return escaped;
}

QString number(double value)
{
    return QString::number(value, 'g', 12);
}

// 填数的框：小数位数照常限制，但不补零(显示 1 而不是 1.000000)
class NumberBox : public QDoubleSpinBox
{
public:
    using QDoubleSpinBox::QDoubleSpinBox;

protected:
    QString textFromValue(double value) const override
    {
        QString text = locale().toString(value, 'f', decimals());
        const QString point = locale().decimalPoint();
        if (text.contains(point)) {
            while (text.endsWith(QLatin1Char('0')))
                text.chop(1);
            if (text.endsWith(point))
                text.chop(point.size());
        }
        return text;
    }
};
} // namespace

VirtualChannelGraphEditor::VirtualChannelGraphEditor(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
{
    m_source = new QComboBox(this);
    m_source->setObjectName(QStringLiteral("virtualSource"));
    m_source->addItem(tr("实际通道"), QStringLiteral("channel"));
    m_source->addItem(tr("正弦波"), QStringLiteral("sine"));
    m_source->addItem(tr("方波"), QStringLiteral("square"));
    m_source->addItem(tr("三角波"), QStringLiteral("triangle"));
    m_source->addItem(tr("噪声"), QStringLiteral("noise"));
    m_source->addItem(tr("常数"), QStringLiteral("constant"));

    m_channel = new QComboBox(this);
    m_channel->setObjectName(QStringLiteral("virtualInputChannel"));
    m_amplitude = new NumberBox(this);
    m_amplitude->setRange(-1e9, 1e9);
    m_amplitude->setDecimals(6);
    m_amplitude->setValue(1.0);
    m_frequency = new NumberBox(this);
    m_frequency->setRange(0.0, 1e6);
    m_frequency->setDecimals(4);
    m_frequency->setValue(1.0);
    m_frequency->setSuffix(tr(" Hz"));
    m_phase = new NumberBox(this);
    m_phase->setRange(-1000.0, 1000.0);
    m_phase->setDecimals(4);
    m_phase->setValue(0.0);
    m_phase->setSuffix(tr(" rad"));
    m_constant = new NumberBox(this);
    m_constant->setRange(-1e9, 1e9);
    m_constant->setDecimals(6);
    m_constant->setValue(1.0);
    m_sampleRate = new NumberBox(this);
    m_sampleRate->setRange(1, 10000);
    m_sampleRate->setDecimals(0);
    m_sampleRate->setValue(1000);
    m_sampleRate->setSuffix(tr(" Hz"));
    m_sampleRate->setToolTip(tr("没有实际数据时的采样率；多个 function 共用其中最高的采样率。\n"
                               "有实际数据时跟随输入，首批数据的 ctx.rate 为 0（尚未测得）。"));

    auto *sourceForm = new QFormLayout;
    sourceForm->addRow(tr("信号源"), m_source);
    sourceForm->addRow(tr("实际通道"), m_channel);
    sourceForm->addRow(tr("幅值"), m_amplitude);
    sourceForm->addRow(tr("频率"), m_frequency);
    sourceForm->addRow(tr("相位"), m_phase);
    sourceForm->addRow(tr("常数"), m_constant);
    // 采样率跟信号源放同一个表单，左边标签和输入框才对得齐
    sourceForm->addRow(tr("虚拟采样率"), m_sampleRate);
    m_sourceForm = sourceForm;

    m_stepCards = new QWidget(this);
    m_stepLayout = new QVBoxLayout(m_stepCards);
    m_stepLayout->setContentsMargins(0, 0, 0, 0);
    m_stepLayout->setSpacing(6);
    m_stepCards->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    m_addStep = new QToolButton(this);
    m_addStep->setText(tr("＋ 添加处理步骤"));
    auto *stepButtons = new QHBoxLayout;
    stepButtons->addWidget(m_addStep);
    stepButtons->addStretch();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(sourceForm);
    // 小标题跟下面「条件分支」分组框的标题同一个样子
    auto *stepsTitle = new QLabel(tr("处理步骤（从上到下依次执行）"), this);
    stepsTitle->setProperty("role", "sectionTitle");
    layout->addWidget(stepsTitle);
    layout->addWidget(m_stepCards);  // 按步骤多少定高度，没有步骤时不留空
    layout->addLayout(stepButtons);

    // 条件分支：当前 value（已经过上面的处理步骤）比较后二选一
    auto *conditionBox = new QGroupBox(tr("条件分支（可选）"), this);
    m_conditionEnabled = new QCheckBox(tr("启用条件分支"), conditionBox);
    m_conditionOp = new QComboBox(conditionBox);
    m_conditionOp->addItem(QStringLiteral(">"), QStringLiteral(">"));
    m_conditionOp->addItem(QStringLiteral(">="), QStringLiteral(">="));
    m_conditionOp->addItem(QStringLiteral("<"), QStringLiteral("<"));
    m_conditionOp->addItem(QStringLiteral("<="), QStringLiteral("<="));
    m_conditionOp->addItem(QStringLiteral("=="), QStringLiteral("=="));
    m_conditionOp->addItem(QStringLiteral("!="), QStringLiteral("!="));
    m_conditionValue = new QComboBox(conditionBox);
    m_conditionValue->setEditable(true);
    m_conditionValue->setCurrentText(QStringLiteral("0"));
    m_trueValue = new QComboBox(conditionBox);
    m_trueValue->setEditable(true);
    m_trueValue->setCurrentText(QStringLiteral("1"));
    m_falseValue = new QComboBox(conditionBox);
    m_falseValue->setEditable(true);
    m_falseValue->setCurrentText(QStringLiteral("0"));
    auto *conditionForm = new QFormLayout(conditionBox);
    conditionForm->addRow(m_conditionEnabled);
    m_conditionFields = new QWidget(conditionBox);
    auto *conditionFieldsForm = new QFormLayout(m_conditionFields);
    conditionFieldsForm->setContentsMargins(0, 0, 0, 0);
    conditionFieldsForm->addRow(tr("当前值比较"), m_conditionOp);
    conditionFieldsForm->addRow(tr("比较对象"), m_conditionValue);
    conditionFieldsForm->addRow(tr("条件成立时设为"), m_trueValue);
    conditionFieldsForm->addRow(tr("条件不成立时设为"), m_falseValue);
    conditionForm->addRow(m_conditionFields);
    layout->addWidget(conditionBox);
    layout->addStretch();  // 多出来的高度放最底下

    connect(m_source, &QComboBox::currentIndexChanged, this, [this] {
        updateSourceFields();
        changed();
    });
    for (QDoubleSpinBox *box : {m_amplitude, m_frequency, m_phase, m_constant, m_sampleRate})
        connect(box, &QDoubleSpinBox::valueChanged, this, [this] { changed(); });
    connect(m_channel, &QComboBox::currentIndexChanged, this, [this] { changed(); });
    connect(m_conditionEnabled, &QCheckBox::toggled, this, [this] {
        updateConditionFields();
        changed();
    });
    connect(m_conditionOp, &QComboBox::currentIndexChanged, this, [this] { changed(); });
    for (QComboBox *box : {m_conditionValue, m_trueValue, m_falseValue})
        connect(box, &QComboBox::currentTextChanged, this, [this] { changed(); });
    connect(m_addStep, &QToolButton::clicked, this, [this] { addStep(); changed(); });

    refreshChannels();
    if (m_store)
        connect(m_store, &ChannelStore::channelsChanged, this, &VirtualChannelGraphEditor::refreshChannels);
    updateSourceFields();
}

void VirtualChannelGraphEditor::refreshChannels()
{
    const QSignalBlocker blocker(m_channel);
    const QString current = m_channel->currentText();
    m_channel->clear();
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (!channel.virtualChannel)
                m_channel->addItem(channel.name);
        }
    }
    if (!current.isEmpty()) {
        if (m_channel->findText(current) < 0)
            m_channel->addItem(current); // 设备暂未连接，仍保留公式引用的名称
        m_channel->setCurrentText(current);
    }
    refreshStepValues();
    refreshConditionValues();
}

void VirtualChannelGraphEditor::refreshConditionValues()
{
    QStringList channels;
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (!channel.virtualChannel)
                channels << channel.name;
        }
    }
    for (QComboBox *box : {m_conditionValue, m_trueValue, m_falseValue}) {
        const QString current = box->currentText();
        box->blockSignals(true);
        box->clear();
        box->addItems(channels);
        box->setCurrentText(current);
        box->blockSignals(false);
    }
}

void VirtualChannelGraphEditor::refreshStepValues()
{
    rebuildStepCards();
}

void VirtualChannelGraphEditor::updateSourceFields()
{
    // 只显示当前信号源用得到的项，用不到的整行藏起来
    const QString source = m_source->currentData().toString();
    const bool periodic = source == QLatin1String("sine") || source == QLatin1String("square")
                          || source == QLatin1String("triangle");
    const auto show = [this](QWidget *field, bool on) {
        field->setEnabled(on);
        m_sourceForm->setRowVisible(field, on);
    };
    show(m_channel, source == QLatin1String("channel"));
    show(m_amplitude, source != QLatin1String("channel") && source != QLatin1String("constant"));
    show(m_frequency, periodic);
    show(m_phase, periodic);
    show(m_constant, source == QLatin1String("constant"));
    // 信号源是实际通道：跟着设备帧算(跟随输入)，用不到虚拟采样率
    show(m_sampleRate, source != QLatin1String("channel"));
    m_sampleRate->setToolTip(source == QLatin1String("channel")
        ? tr("信号源是实际通道：跟随设备帧计算，设备停发就停，用不到采样率。")
        : tr("没有设备数据时的采样率；多个持续生成的 function 共用其中最高的采样率。"));
    updateConditionFields();
}

void VirtualChannelGraphEditor::updateConditionFields()
{
    const bool on = m_conditionEnabled->isChecked();
    m_conditionOp->setEnabled(on);
    m_conditionValue->setEnabled(on);
    m_trueValue->setEnabled(on);
    m_falseValue->setEnabled(on);
    if (m_conditionFields)
        m_conditionFields->setVisible(on);
}

void VirtualChannelGraphEditor::resetToDefault()
{
    m_loading = true;
    m_source->setCurrentIndex(m_source->findData(QStringLiteral("sine")));
    m_amplitude->setValue(1.0);
    m_frequency->setValue(1.0);
    m_phase->setValue(0.0);
    m_constant->setValue(1.0);
    m_sampleRate->setValue(1000.0);
    m_conditionEnabled->setChecked(false);
    m_conditionOp->setCurrentIndex(0);
    m_conditionValue->setCurrentText(QStringLiteral("0"));
    m_trueValue->setCurrentText(QStringLiteral("1"));
    m_falseValue->setCurrentText(QStringLiteral("0"));
    m_steps.clear();
    rebuildStepCards();
    m_loading = false;
    updateSourceFields();
}

void VirtualChannelGraphEditor::addStep(const QString &opKey, const QString &value)
{
    m_steps.push_back({opKey, value, QString()});
    rebuildStepCards();
    if (!m_loading)
        changed();
}

void VirtualChannelGraphEditor::rebuildStepCards()
{
    while (QLayoutItem *item = m_stepLayout->takeAt(0)) {
        if (QWidget *widget = item->widget())
            widget->deleteLater();
        delete item;
    }
    m_stepCards->setVisible(!m_steps.empty());  // 没有步骤：标题下面直接是「＋ 添加处理步骤」

    QStringList channels;
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (!channel.virtualChannel)
                channels << channel.name;
        }
    }

    for (int i = 0; i < int(m_steps.size()); ++i) {
        auto *card = new QFrame(m_stepCards);
        card->setFrameShape(QFrame::StyledPanel);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(6, 4, 6, 4);

        auto *op = new QComboBox(card);
        op->addItem(tr("加"), QStringLiteral("+"));
        op->addItem(tr("减"), QStringLiteral("-"));
        op->addItem(tr("乘"), QStringLiteral("*"));
        op->addItem(tr("除"), QStringLiteral("/"));
        op->addItem(tr("绝对值"), QStringLiteral("abs"));
        op->addItem(tr("四舍五入"), QStringLiteral("round"));
        op->addItem(tr("向下取整"), QStringLiteral("floor"));
        op->addItem(tr("向上取整"), QStringLiteral("ceil"));
        op->addItem(tr("平方"), QStringLiteral("square"));
        op->addItem(tr("开方"), QStringLiteral("sqrt"));
        op->addItem(tr("限幅"), QStringLiteral("clamp"));
        op->addItem(tr("滑动平均"), QStringLiteral("movingAverage"));
        op->addItem(tr("一阶低通"), QStringLiteral("lowPass"));
        op->addItem(tr("一阶高通"), QStringLiteral("highPass"));
        op->setCurrentIndex(qMax(0, op->findData(m_steps[size_t(i)].op)));

        auto *value = new QComboBox(card);
        value->setEditable(true);
        value->addItems(channels);
        value->setCurrentText(m_steps[size_t(i)].value);
        value->lineEdit()->setPlaceholderText(tr("常数，或选择通道名"));

        auto *value2 = new QComboBox(card);
        value2->setEditable(true);
        value2->addItems(channels);
        value2->setCurrentText(m_steps[size_t(i)].value2);
        value2->lineEdit()->setPlaceholderText(tr("限幅上限"));

        auto *up = new QToolButton(card);
        Theme::setButtonIcon(up, QStringLiteral("arrow-up"), QStringLiteral("iconText"), 13);
        up->setToolTip(tr("上移"));
        up->setEnabled(i > 0);
        auto *down = new QToolButton(card);
        Theme::setButtonIcon(down, QStringLiteral("arrow-down"), QStringLiteral("iconText"), 13);
        down->setToolTip(tr("下移"));
        down->setEnabled(i + 1 < int(m_steps.size()));
        auto *remove = new QToolButton(card);
        remove->setObjectName(QStringLiteral("closeButton"));
        Theme::setButtonIcon(remove, QStringLiteral("close"), QStringLiteral("iconText"), 11);
        remove->setToolTip(tr("删除这一步"));

        row->addWidget(op);
        row->addWidget(value, 1);
        row->addWidget(value2, 1);
        row->addWidget(up);
        row->addWidget(down);
        row->addWidget(remove);
        m_stepLayout->addWidget(card);

        auto updateFields = [op, value, value2] {
            const QString key = op->currentData().toString();
            const bool noArgument = key == QLatin1String("abs") || key == QLatin1String("round")
                                    || key == QLatin1String("floor") || key == QLatin1String("ceil")
                                    || key == QLatin1String("square") || key == QLatin1String("sqrt");
            value->setVisible(!noArgument);
            if (key == QLatin1String("movingAverage")) {
                value->lineEdit()->setPlaceholderText(tr("窗口点数：2～1000"));
                value->setToolTip(tr("对最近 N 个有效采样点求平均；开始时按已有点数计算。"));
            } else if (key == QLatin1String("lowPass") || key == QLatin1String("highPass")) {
                value->lineEdit()->setPlaceholderText(tr("平滑系数：0～1"));
                value->setToolTip(tr("低通：越小越平滑；高通：越接近 1，保留的低频越多。"));
            } else {
                value->lineEdit()->setPlaceholderText(
                    key == QLatin1String("clamp") ? tr("限幅下限") : tr("常数，或选择通道名"));
                value->setToolTip(QString());
            }
            value2->setVisible(key == QLatin1String("clamp"));
            value2->lineEdit()->setPlaceholderText(tr("限幅上限"));
        };
        updateFields();
        connect(op, &QComboBox::currentIndexChanged, this, [this, i, op, value, updateFields] {
            m_steps[size_t(i)].op = op->currentData().toString();
            if (m_steps[size_t(i)].op == QLatin1String("movingAverage"))
                m_steps[size_t(i)].value = QStringLiteral("5");
            else if (m_steps[size_t(i)].op == QLatin1String("lowPass")
                     || m_steps[size_t(i)].op == QLatin1String("highPass"))
                m_steps[size_t(i)].value = QStringLiteral("0.2");
            QSignalBlocker blocker(value);
            value->setCurrentText(m_steps[size_t(i)].value);
            updateFields();
            if (!m_loading) changed();
        });
        connect(value, &QComboBox::currentTextChanged, this, [this, i](const QString &text) {
            m_steps[size_t(i)].value = text;
            if (!m_loading) changed();
        });
        connect(value2, &QComboBox::currentTextChanged, this, [this, i](const QString &text) {
            m_steps[size_t(i)].value2 = text;
            if (!m_loading) changed();
        });
        connect(up, &QToolButton::clicked, this, [this, i] { moveStep(i, -1); });
        connect(down, &QToolButton::clicked, this, [this, i] { moveStep(i, 1); });
        connect(remove, &QToolButton::clicked, this, [this, i] { removeStep(i); });
    }
    m_stepLayout->addStretch();
}

void VirtualChannelGraphEditor::moveStep(int index, int delta)
{
    const int target = index + delta;
    if (index < 0 || index >= int(m_steps.size()) || target < 0 || target >= int(m_steps.size()))
        return;
    std::swap(m_steps[size_t(index)], m_steps[size_t(target)]);
    rebuildStepCards();
    changed();
}

void VirtualChannelGraphEditor::removeStep(int index)
{
    if (index < 0 || index >= int(m_steps.size()))
        return;
    m_steps.erase(m_steps.begin() + index);
    rebuildStepCards();
    changed();
}

void VirtualChannelGraphEditor::changed()
{
    if (m_loading)
        return;
    emit graphChanged(code());
}

QString VirtualChannelGraphEditor::sourceExpression() const
{
    const QString source = m_source->currentData().toString();
    if (source == QLatin1String("channel"))
        return QStringLiteral("ctx.value(\"%1\")").arg(escapeJs(m_channel->currentText()));
    if (source == QLatin1String("sine")) {
        return QStringLiteral("%1 * Math.sin(2 * Math.PI * %2 * ctx.time + %3)")
            .arg(number(m_amplitude->value()), number(m_frequency->value()), number(m_phase->value()));
    }
    if (source == QLatin1String("square")) {
        return QStringLiteral("%1 * (Math.sin(2 * Math.PI * %2 * ctx.time + %3) >= 0 ? 1 : -1)")
            .arg(number(m_amplitude->value()), number(m_frequency->value()), number(m_phase->value()));
    }
    if (source == QLatin1String("triangle")) {
        return QStringLiteral("%1 * (2 / Math.PI) * Math.asin(Math.sin(2 * Math.PI * %2 * ctx.time + %3))")
            .arg(number(m_amplitude->value()), number(m_frequency->value()), number(m_phase->value()));
    }
    if (source == QLatin1String("noise"))
        return QStringLiteral("%1 * (Math.random() * 2 - 1)").arg(number(m_amplitude->value()));
    return number(m_constant->value());
}

QString VirtualChannelGraphEditor::stepExpression(const QString &value) const
{
    bool ok = false;
    const double constant = value.toDouble(&ok);
    if (ok)
        return number(constant);
    return QStringLiteral("ctx.value(\"%1\")").arg(escapeJs(value));
}

QString VirtualChannelGraphEditor::code() const
{
    QJsonObject graph;
    graph.insert(QStringLiteral("source"), m_source->currentData().toString());
    graph.insert(QStringLiteral("channel"), m_channel->currentText());
    graph.insert(QStringLiteral("amplitude"), m_amplitude->value());
    graph.insert(QStringLiteral("frequency"), m_frequency->value());
    graph.insert(QStringLiteral("phase"), m_phase->value());
    graph.insert(QStringLiteral("constant"), m_constant->value());
    graph.insert(QStringLiteral("sampleRate"), m_sampleRate->value());

    QJsonArray steps;
    for (const Step &step : m_steps) {
        steps.append(QJsonObject{{QStringLiteral("op"), step.op},
                                 {QStringLiteral("value"), step.value},
                                 {QStringLiteral("value2"), step.value2}});
    }
    graph.insert(QStringLiteral("steps"), steps);
    graph.insert(QStringLiteral("condition"),
                 QJsonObject{{QStringLiteral("enabled"), m_conditionEnabled->isChecked()},
                             {QStringLiteral("op"), m_conditionOp->currentData().toString()},
                             {QStringLiteral("value"), m_conditionValue->currentText()},
                             {QStringLiteral("true"), m_trueValue->currentText()},
                             {QStringLiteral("false"), m_falseValue->currentText()}});

    QString body = QStringLiteral("function tick(ctx) {\n    let value = %1;\n").arg(sourceExpression());
    for (size_t i = 0; i < m_steps.size(); ++i) {
        const Step &step = m_steps[i];
        const QString state = QStringLiteral("ctx.state.f%1").arg(i);
        if (step.op == QLatin1String("clamp")) {
            body += QStringLiteral("    value = Math.min(%1, Math.max(%2, value));\n")
                        .arg(stepExpression(step.value2), stepExpression(step.value));
        } else if (step.op == QLatin1String("abs")) {
            body += QStringLiteral("    value = Math.abs(value);\n");
        } else if (step.op == QLatin1String("round")) {
            body += QStringLiteral("    value = Math.round(value);\n");
        } else if (step.op == QLatin1String("floor")) {
            body += QStringLiteral("    value = Math.floor(value);\n");
        } else if (step.op == QLatin1String("ceil")) {
            body += QStringLiteral("    value = Math.ceil(value);\n");
        } else if (step.op == QLatin1String("square")) {
            body += QStringLiteral("    value = value * value;\n");
        } else if (step.op == QLatin1String("sqrt")) {
            body += QStringLiteral("    value = Math.sqrt(value);\n");
        } else if (step.op == QLatin1String("movingAverage")) {
            body += QStringLiteral("    { const n = Math.max(2, Math.min(1000, Math.round(Number(%1) || 5)));\n"
                                   "      if (!%2 || !Array.isArray(%2.samples)) %2 = { samples: [], sum: 0 };\n"
                                   "      if (Number.isFinite(value)) {\n"
                                   "        %2.samples.push(value); %2.sum += value;\n"
                                   "        while (%2.samples.length > n) %2.sum -= %2.samples.shift();\n"
                                   "        value = %2.sum / %2.samples.length;\n"
                                   "      }\n    }\n").arg(stepExpression(step.value), state);
        } else if (step.op == QLatin1String("lowPass")) {
            body += QStringLiteral("    { const a = Math.max(0, Math.min(1, Number(%1)));\n"
                                   "      if (Number.isFinite(value) && Number.isFinite(a)) {\n"
                                   "        %2 = Number.isFinite(%2) ? %2 + a * (value - %2) : value;\n"
                                   "        value = %2;\n"
                                   "      }\n    }\n").arg(stepExpression(step.value), state);
        } else if (step.op == QLatin1String("highPass")) {
            body += QStringLiteral("    { const a = Math.max(0, Math.min(1, Number(%1)));\n"
                                   "      if (Number.isFinite(value) && Number.isFinite(a)) {\n"
                                   "        if (!%2 || !Number.isFinite(%2.x)) %2 = { x: value, y: 0 };\n"
                                   "        else %2 = { x: value, y: a * (%2.y + value - %2.x) };\n"
                                   "        value = %2.y;\n"
                                   "      }\n    }\n").arg(stepExpression(step.value), state);
        } else {
            body += QStringLiteral("    value = value %1 %2;\n")
                        .arg(step.op, stepExpression(step.value));
        }
    }
    if (m_conditionEnabled->isChecked()) {
        body += QStringLiteral("    if (value %1 %2) {\n")
                    .arg(m_conditionOp->currentData().toString(),
                         stepExpression(m_conditionValue->currentText()));
        body += QStringLiteral("        value = %1;\n")
                    .arg(stepExpression(m_trueValue->currentText()));
        body += QStringLiteral("    } else {\n");
        body += QStringLiteral("        value = %1;\n")
                    .arg(stepExpression(m_falseValue->currentText()));
        body += QStringLiteral("    }\n");
    }
    body += QStringLiteral("    return value;\n}\n");
    body += QStringLiteral("tick.sampleRate = %1;\n").arg(int(m_sampleRate->value()));

    const QByteArray graphJson = QJsonDocument(graph).toJson(QJsonDocument::Compact).toBase64();
    const QByteArray hash = QCryptographicHash::hash(body.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("// velix-graph: ") + QString::fromLatin1(graphJson) + QLatin1Char('\n')
           + QStringLiteral("// velix-graph-hash: ") + QString::fromLatin1(hash) + QLatin1Char('\n')
           + body;
}

bool VirtualChannelGraphEditor::applyCode(const QString &text)
{
    QStringList bodyLines;
    QString graphText;
    QString hashText;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.startsWith(QLatin1String(kGraphPrefix)))
            graphText = line.mid(int(qstrlen(kGraphPrefix)));
        else if (line.startsWith(QLatin1String(kHashPrefix)))
            hashText = line.mid(int(qstrlen(kHashPrefix)));
        else
            bodyLines.append(line);
    }
    if (graphText.isEmpty() || hashText.isEmpty())
        return false;
    const QString body = bodyLines.join(QLatin1Char('\n'));

    const QByteArray actualHash =
        QCryptographicHash::hash(body.toUtf8(), QCryptographicHash::Sha256).toHex();
    if (actualHash != hashText.toLatin1())
        return false;

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromBase64(graphText.toLatin1()), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    const QJsonObject graph = document.object();

    m_loading = true;
    const int sourceIndex = m_source->findData(graph.value(QStringLiteral("source")).toString());
    if (sourceIndex >= 0)
        m_source->setCurrentIndex(sourceIndex);
    const QString channelName = graph.value(QStringLiteral("channel")).toString();
    if (!channelName.isEmpty() && m_channel->findText(channelName) < 0)
        m_channel->addItem(channelName);
    m_channel->setCurrentText(channelName);
    m_amplitude->setValue(graph.value(QStringLiteral("amplitude")).toDouble());
    m_frequency->setValue(graph.value(QStringLiteral("frequency")).toDouble());
    m_phase->setValue(graph.value(QStringLiteral("phase")).toDouble());
    m_constant->setValue(graph.value(QStringLiteral("constant")).toDouble());
    m_sampleRate->setValue(graph.value(QStringLiteral("sampleRate")).toDouble(1000));
    const QJsonObject condition = graph.value(QStringLiteral("condition")).toObject();
    m_conditionEnabled->setChecked(condition.value(QStringLiteral("enabled")).toBool());
    const int opIndex = m_conditionOp->findData(condition.value(QStringLiteral("op")).toString());
    if (opIndex >= 0)
        m_conditionOp->setCurrentIndex(opIndex);
    m_conditionValue->setCurrentText(condition.value(QStringLiteral("value")).toString(QStringLiteral("0")));
    m_trueValue->setCurrentText(condition.value(QStringLiteral("true")).toString(QStringLiteral("1")));
    m_falseValue->setCurrentText(condition.value(QStringLiteral("false")).toString(QStringLiteral("0")));
    m_steps.clear();
    const QJsonArray steps = graph.value(QStringLiteral("steps")).toArray();
    for (const QJsonValue &stepValue : steps) {
        const QJsonObject step = stepValue.toObject();
        m_steps.push_back({step.value(QStringLiteral("op")).toString(),
                           step.value(QStringLiteral("value")).toString(),
                           step.value(QStringLiteral("value2")).toString()});
    }
    rebuildStepCards();
    m_loading = false;
    updateSourceFields();
    updateConditionFields();
    return true;
}

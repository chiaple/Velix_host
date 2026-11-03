#include "ui/virtualchannelgrapheditor.h"

#include <QCryptographicHash>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QSignalBlocker>

#include "data/channelstore.h"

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
    m_amplitude = new QDoubleSpinBox(this);
    m_amplitude->setRange(-1e9, 1e9);
    m_amplitude->setDecimals(6);
    m_amplitude->setValue(1.0);
    m_frequency = new QDoubleSpinBox(this);
    m_frequency->setRange(0.0, 1e6);
    m_frequency->setDecimals(4);
    m_frequency->setValue(1.0);
    m_frequency->setSuffix(tr(" Hz"));
    m_phase = new QDoubleSpinBox(this);
    m_phase->setRange(-1000.0, 1000.0);
    m_phase->setDecimals(4);
    m_phase->setValue(0.0);
    m_phase->setSuffix(tr(" rad"));
    m_constant = new QDoubleSpinBox(this);
    m_constant->setRange(-1e9, 1e9);
    m_constant->setDecimals(6);
    m_constant->setValue(1.0);
    m_sampleRate = new QDoubleSpinBox(this);
    m_sampleRate->setRange(1, 10000);
    m_sampleRate->setDecimals(0);
    m_sampleRate->setValue(1000);
    m_sampleRate->setSuffix(tr(" Hz"));
    m_sampleRate->setToolTip(tr("没有实际数据时的采样率；多个虚拟通道共用其中最高的采样率。\n"
                               "有实际数据时跟随输入，首批数据的 ctx.rate 为 0（尚未测得）。"));

    auto *sourceForm = new QFormLayout;
    sourceForm->addRow(tr("信号源"), m_source);
    sourceForm->addRow(tr("实际通道"), m_channel);
    sourceForm->addRow(tr("幅值"), m_amplitude);
    sourceForm->addRow(tr("频率"), m_frequency);
    sourceForm->addRow(tr("相位"), m_phase);
    sourceForm->addRow(tr("常数"), m_constant);

    m_steps = new QTableWidget(0, 2, this);
    m_steps->setHorizontalHeaderLabels({tr("运算"), tr("数值 / 通道")});
    m_steps->verticalHeader()->hide();
    m_steps->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    m_steps->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_steps->setColumnWidth(0, 110);
    m_steps->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_steps->setSelectionMode(QAbstractItemView::SingleSelection);

    m_addStep = new QToolButton(this);
    m_addStep->setText(tr("＋ 步骤"));
    m_removeStep = new QToolButton(this);
    m_removeStep->setText(tr("－ 删除选中"));
    auto *stepButtons = new QHBoxLayout;
    stepButtons->addWidget(m_addStep);
    stepButtons->addWidget(m_removeStep);
    stepButtons->addStretch();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(sourceForm);
    layout->addWidget(new QLabel(tr("处理步骤（从上到下依次执行）"), this));
    layout->addWidget(m_steps, 1);
    layout->addLayout(stepButtons);
    auto *rateForm = new QFormLayout;
    rateForm->addRow(tr("虚拟采样率"), m_sampleRate);
    layout->addLayout(rateForm);

    connect(m_source, &QComboBox::currentIndexChanged, this, [this] {
        updateSourceFields();
        changed();
    });
    for (QDoubleSpinBox *box : {m_amplitude, m_frequency, m_phase, m_constant, m_sampleRate})
        connect(box, &QDoubleSpinBox::valueChanged, this, [this] { changed(); });
    connect(m_channel, &QComboBox::currentIndexChanged, this, [this] { changed(); });
    connect(m_addStep, &QToolButton::clicked, this, [this] { addStep(); changed(); });
    connect(m_removeStep, &QToolButton::clicked, this, [this] {
        const int row = m_steps->currentRow();
        if (row >= 0) {
            m_steps->removeRow(row);
            changed();
        }
    });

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
}

void VirtualChannelGraphEditor::refreshStepValues()
{
    QStringList channels;
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (!channel.virtualChannel)
                channels << channel.name;
        }
    }
    for (int row = 0; row < m_steps->rowCount(); ++row) {
        auto *value = qobject_cast<QComboBox *>(m_steps->cellWidget(row, 1));
        if (!value)
            continue;
        const QString current = value->currentText();
        value->blockSignals(true);
        value->clear();
        value->addItems(channels);
        value->setCurrentText(current);
        value->blockSignals(false);
    }
}

void VirtualChannelGraphEditor::updateSourceFields()
{
    const QString source = m_source->currentData().toString();
    m_channel->setEnabled(source == QLatin1String("channel"));
    m_amplitude->setEnabled(source != QLatin1String("channel")
                            && source != QLatin1String("constant"));
    m_frequency->setEnabled(source == QLatin1String("sine")
                            || source == QLatin1String("square")
                            || source == QLatin1String("triangle"));
    m_phase->setEnabled(m_frequency->isEnabled());
    m_constant->setEnabled(source == QLatin1String("constant"));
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
    m_steps->setRowCount(0);
    m_loading = false;
    updateSourceFields();
}

void VirtualChannelGraphEditor::addStep(const QString &opKey, const QString &value)
{
    const int row = m_steps->rowCount();
    m_steps->insertRow(row);

    auto *op = new QComboBox(m_steps);
    op->addItem(tr("加"), QStringLiteral("+"));
    op->addItem(tr("减"), QStringLiteral("-"));
    op->addItem(tr("乘"), QStringLiteral("*"));
    op->addItem(tr("除"), QStringLiteral("/"));
    op->setCurrentIndex(qMax(0, op->findData(opKey)));

    auto *valueBox = new QComboBox(m_steps);
    valueBox->setEditable(true);
    if (m_store) {
        for (int i = 0; i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (!channel.virtualChannel)
                valueBox->addItem(channel.name);
        }
    }
    valueBox->setCurrentText(value);
    valueBox->lineEdit()->setPlaceholderText(tr("常数，或选择通道名"));

    m_steps->setCellWidget(row, 0, op);
    m_steps->setCellWidget(row, 1, valueBox);
    connect(op, &QComboBox::currentIndexChanged, this, [this] { if (!m_loading) changed(); });
    connect(valueBox, &QComboBox::currentTextChanged, this, [this] { if (!m_loading) changed(); });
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
    for (int row = 0; row < m_steps->rowCount(); ++row) {
        auto *op = qobject_cast<QComboBox *>(m_steps->cellWidget(row, 0));
        auto *value = qobject_cast<QComboBox *>(m_steps->cellWidget(row, 1));
        if (!op || !value)
            continue;
        QJsonObject step;
        step.insert(QStringLiteral("op"), op->currentData().toString());
        step.insert(QStringLiteral("value"), value->currentText());
        steps.append(step);
    }
    graph.insert(QStringLiteral("steps"), steps);

    QString body = QStringLiteral("function tick(ctx) {\n    let value = %1;\n").arg(sourceExpression());
    for (int row = 0; row < m_steps->rowCount(); ++row) {
        auto *op = qobject_cast<QComboBox *>(m_steps->cellWidget(row, 0));
        auto *value = qobject_cast<QComboBox *>(m_steps->cellWidget(row, 1));
        if (!op || !value)
            continue;
        body += QStringLiteral("    value = value %1 %2;\n")
                    .arg(op->currentData().toString(), stepExpression(value->currentText()));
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
    m_steps->setRowCount(0);
    const QJsonArray steps = graph.value(QStringLiteral("steps")).toArray();
    for (const QJsonValue &stepValue : steps) {
        const QJsonObject step = stepValue.toObject();
        addStep(step.value(QStringLiteral("op")).toString(), step.value(QStringLiteral("value")).toString());
    }
    m_loading = false;
    updateSourceFields();
    return true;
}

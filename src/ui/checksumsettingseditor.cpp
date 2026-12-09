#include "ui/checksumsettingseditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpressionValidator>
#include <QSpinBox>
#include <QStyle>

namespace {

QString hexText(quint64 value)
{
    return QString::number(value, 16).toUpper();
}

bool parseHexField(const QString &text, quint64 *out)
{
    QString t = text.trimmed();
    if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        t = t.mid(2);
    bool ok = false;
    *out = t.isEmpty() ? 0 : t.toULongLong(&ok, 16);
    return t.isEmpty() || ok;
}

// 空的算 fallback；读不成非负整数返回 false
bool parseOffset(const QString &text, qint64 fallback, qint64 *out)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        *out = fallback;
        return true;
    }
    bool ok = false;
    *out = t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? t.mid(2).toLongLong(&ok, 16) : t.toLongLong(&ok);
    return ok && *out >= 0;
}

void setError(QWidget *widget, bool error)
{
    widget->setProperty("error", error);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

}  // namespace

ChecksumSettingsEditor::ChecksumSettingsEditor(Layout layout, QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("checksumSettings"));
    const bool compact = layout == Layout::Compact;
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(compact ? 6 : 8);

    // 算法 + 6 个参数
    m_model = new QComboBox(this);
    m_model->setObjectName(QStringLiteral("checksumModel"));
    for (const Checksum::CrcPreset &preset : Checksum::presets())
        m_model->addItem(preset.name);
    m_model->addItem(tr("自定义"));
    m_model->setMaxVisibleItems(24);
    connect(m_model, &QComboBox::currentIndexChanged, this, &ChecksumSettingsEditor::applyPreset);

    m_width = new QSpinBox(this);
    m_width->setRange(1, 64);
    m_width->setSuffix(tr(" 位"));
    const auto hexEdit = [this](const QString &tip) {
        auto *edit = new QLineEdit(this);
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("(0[xX])?[0-9A-Fa-f]{0,16}")), edit));
        edit->setToolTip(tip);
        edit->setMaximumWidth(150);
        return edit;
    };
    m_poly = hexEdit(tr("多项式(十六进制，正序，不含最高位)"));
    m_init = hexEdit(tr("初值(十六进制)"));
    m_xorOut = hexEdit(tr("结果异或值(十六进制)"));
    m_refIn = new QCheckBox(tr("输入反转"), this);
    m_refOut = new QCheckBox(tr("输出反转"), this);
    connect(m_width, &QSpinBox::valueChanged, this, &ChecksumSettingsEditor::parametersEdited);
    for (QLineEdit *edit : {m_poly, m_init, m_xorOut})
        connect(edit, &QLineEdit::textEdited, this, &ChecksumSettingsEditor::parametersEdited);
    for (QCheckBox *check : {m_refIn, m_refOut})
        connect(check, &QCheckBox::toggled, this, &ChecksumSettingsEditor::parametersEdited);

    const auto caption = [this](const QString &text) { return new QLabel(text, this); };
    const auto row = [] {
        auto *box = new QHBoxLayout;
        box->setSpacing(6);
        return box;
    };
    int line = 0;
    auto *params = row();
    params->addWidget(m_model);
    params->addSpacing(8);
    params->addWidget(caption(tr("位宽")));
    params->addWidget(m_width);
    if (compact) {
        params->addStretch(1);
        grid->addWidget(caption(tr("算法")), line, 0);
        grid->addLayout(params, line++, 1);
        params = row();
    }
    params->addWidget(caption(tr("多项式")));
    params->addWidget(m_poly);
    params->addWidget(caption(tr("初值")));
    params->addWidget(m_init);
    params->addWidget(caption(tr("结果异或")));
    params->addWidget(m_xorOut);
    if (compact) {
        params->addStretch(1);
        grid->addLayout(params, line++, 1);
        params = row();
    }
    params->addWidget(m_refIn);
    params->addWidget(m_refOut);
    params->addStretch(1);
    if (!compact)
        grid->addWidget(caption(tr("算法")), line, 0);
    grid->addLayout(params, line++, 1);

    m_summary = new QLabel(this);
    m_summary->setProperty("role", "note");
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_summary->setWordWrap(compact);
    grid->addWidget(m_summary, line++, 1);

    // 字节区间
    const auto offsetEdit = [this](const QString &placeholder, const QString &tip) {
        auto *edit = new QLineEdit(this);
        edit->setPlaceholderText(placeholder);
        edit->setToolTip(tip);
        edit->setMaximumWidth(110);
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("(0[xX][0-9A-Fa-f]{0,15}|[0-9]{0,18})")), edit));
        return edit;
    };
    m_start = offsetEdit(QStringLiteral("0"), tr("从第几个字节开始(0 起；可写 0x 十六进制)"));
    m_end = offsetEdit(tr("末尾"), tr("到第几个字节之前结束(不含该字节)；留空表示到末尾"));
    m_excludeTail = offsetEdit(QStringLiteral("0"), tr("再去掉末尾多少字节：固件包末尾自带校验码时填其字节数"));
    for (QLineEdit *edit : {m_start, m_end, m_excludeTail})
        connect(edit, &QLineEdit::textEdited, this, &ChecksumSettingsEditor::parametersEdited);
    m_rangeError = new QLabel(this);
    m_rangeError->setProperty("role", "note");
    m_rangeError->setProperty("error", true);
    auto *range = row();
    range->addWidget(caption(tr("起始偏移")));
    range->addWidget(m_start);
    range->addWidget(caption(tr("结束偏移")));
    range->addWidget(m_end);
    range->addWidget(caption(tr("排除末尾")));
    range->addWidget(m_excludeTail);
    range->addWidget(caption(tr("字节")));
    range->addWidget(m_rangeError);
    range->addStretch(1);
    grid->addWidget(caption(tr("字节区间")), line, 0);
    grid->addLayout(range, line++, 1);

    // 输出写法
    m_base = new QComboBox(this);
    m_base->addItem(tr("十六进制"));
    m_base->addItem(tr("十进制"));
    m_base->addItem(tr("二进制"));
    m_order = new QComboBox(this);
    m_order->addItem(tr("高字节在前"));
    m_order->addItem(tr("低字节在前"));
    m_order->setToolTip(tr("多字节校验值的字节顺序；Modbus RTU 等协议为低字节在前"));
    m_prefix = new QCheckBox(tr("带 0x 前缀"), this);
    m_uppercase = new QCheckBox(tr("大写"), this);
    connect(m_base, &QComboBox::currentIndexChanged, this, &ChecksumSettingsEditor::outputEdited);
    connect(m_order, &QComboBox::currentIndexChanged, this, &ChecksumSettingsEditor::outputEdited);
    connect(m_prefix, &QCheckBox::toggled, this, &ChecksumSettingsEditor::outputEdited);
    connect(m_uppercase, &QCheckBox::toggled, this, &ChecksumSettingsEditor::outputEdited);
    auto *output = row();
    output->addWidget(m_base);
    output->addWidget(m_order);
    output->addWidget(m_prefix);
    output->addWidget(m_uppercase);
    m_outputNote = new QLabel(this);
    m_outputNote->setProperty("role", "note");
    m_outputNote->setWordWrap(compact);
    m_outputNote->hide();
    if (!compact) {
        output->addSpacing(8);
        output->addWidget(m_outputNote);
    }
    output->addStretch(1);
    grid->addWidget(caption(tr("输出格式")), line, 0);
    grid->addLayout(output, line++, 1);
    if (compact)
        grid->addWidget(m_outputNote, line++, 1);
    grid->setColumnStretch(1, 1);

    updateFields();
}

void ChecksumSettingsEditor::setSettings(const Checksum::Settings &settings)
{
    m_settings = settings;
    updateFields();
}

void ChecksumSettingsEditor::setOutputNote(const QString &text)
{
    m_outputNote->setText(text);
    m_outputNote->setVisible(!text.isEmpty());
}

int ChecksumSettingsEditor::customIndex() const
{
    return m_model->count() - 1;
}

void ChecksumSettingsEditor::setVariableNames(const QStringList &names)
{
    m_updating = true;
    // 预设之后、「自定义」之前；先去掉上次加的
    while (m_model->count() > Checksum::presets().size() + 1)
        m_model->removeItem(Checksum::presets().size());
    int at = int(Checksum::presets().size());
    for (const QString &name : names)
        m_model->insertItem(at++, QStringLiteral("${%1}").arg(name));
    m_updating = false;
    updateFields();
}

bool ChecksumSettingsEditor::hasError() const
{
    for (QWidget *widget : {static_cast<QWidget *>(m_poly), static_cast<QWidget *>(m_init), static_cast<QWidget *>(m_xorOut)}) {
        if (widget->property("error").toBool())
            return true;
    }
    return !m_rangeError->text().isEmpty();
}

// 界面跟着 m_settings 填一遍(不触发「改了参数」)
void ChecksumSettingsEditor::updateFields()
{
    m_updating = true;
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    int index = m_model->findText(m_settings.preset);
    if (index < 0 && variableModel()) {
        // 写了下拉框里没有的变量(如手写代码)：补上一项
        index = customIndex();
        m_model->insertItem(index, m_settings.preset);
    }
    if (index < 0 || m_settings.preset.isEmpty())
        index = customIndex();
    m_model->setCurrentIndex(index);
    const bool editable = !variableModel();
    for (QWidget *w : {static_cast<QWidget *>(m_width), static_cast<QWidget *>(m_poly), static_cast<QWidget *>(m_init),
                       static_cast<QWidget *>(m_xorOut), static_cast<QWidget *>(m_refIn), static_cast<QWidget *>(m_refOut)})
        w->setEnabled(editable);
    m_width->setValue(spec.width);
    m_poly->setText(hexText(spec.poly));
    m_init->setText(hexText(spec.init));
    m_xorOut->setText(hexText(spec.xorOut));
    for (QLineEdit *edit : {m_poly, m_init, m_xorOut})
        setError(edit, false);
    m_refIn->setChecked(spec.refIn);
    m_refOut->setChecked(spec.refOut);
    m_start->setText(m_settings.range.start > 0 ? QString::number(m_settings.range.start) : QString());
    m_end->setText(m_settings.range.end >= 0 ? QString::number(m_settings.range.end) : QString());
    m_excludeTail->setText(m_settings.range.excludeTail > 0 ? QString::number(m_settings.range.excludeTail) : QString());
    m_rangeError->clear();
    m_base->setCurrentIndex(int(m_settings.output.base));
    m_order->setCurrentIndex(m_settings.output.bigEndian ? 0 : 1);
    m_prefix->setChecked(m_settings.output.prefix);
    m_uppercase->setChecked(m_settings.output.uppercase);
    m_updating = false;
    updateSummary();
}

void ChecksumSettingsEditor::updateSummary()
{
    if (variableModel()) {
        m_summary->setText(tr("运行时按变量 %1 的值选择校验模型，例如 CRC-32、CRC-16/MODBUS").arg(m_settings.preset));
        return;
    }
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    const int digits = (spec.width + 3) / 4;
    const auto hex = [digits](quint64 v) { return QStringLiteral("0x") + QString::number(v, 16).toUpper().rightJustified(digits, QLatin1Char('0')); };
    m_summary->setText(tr("%1 位 · 多项式 %2 · 初值 %3 · 结果异或 %4 · %5 · %6")
                           .arg(spec.width)
                           .arg(hex(spec.poly), hex(spec.init), hex(spec.xorOut),
                                spec.refIn ? tr("输入反转") : tr("输入不反转"), spec.refOut ? tr("输出反转") : tr("输出不反转")));
}

void ChecksumSettingsEditor::applyPreset(int index)
{
    if (m_updating)
        return;
    if (index >= 0 && index < Checksum::presets().size()) {
        m_settings.preset = Checksum::presets().at(index).name;
        m_settings.spec = Checksum::presets().at(index).spec;
    } else if (index >= 0 && index < customIndex()) {
        m_settings.preset = m_model->itemText(index);  // ${变量}
    } else {
        // 选「自定义」：以当前参数为起点
        m_settings.spec = m_settings.effectiveSpec();
        m_settings.preset.clear();
    }
    updateFields();
    emit changed();
}

void ChecksumSettingsEditor::parametersEdited()
{
    if (m_updating)
        return;
    Checksum::CrcSpec spec;
    spec.width = m_width->value();
    spec.refIn = m_refIn->isChecked();
    spec.refOut = m_refOut->isChecked();
    const bool hexOk = parseHexField(m_poly->text(), &spec.poly) && parseHexField(m_init->text(), &spec.init)
                       && parseHexField(m_xorOut->text(), &spec.xorOut);
    const quint64 mask = spec.mask();
    const bool fits = !((spec.poly | spec.init | spec.xorOut) & ~mask);
    for (QLineEdit *edit : {m_poly, m_init, m_xorOut}) {
        quint64 v = 0;
        setError(edit, !parseHexField(edit->text(), &v) || (v & ~mask));
    }
    if (hexOk && fits) {
        m_settings.spec = spec;
        m_settings.preset = Checksum::presetName(spec);  // 正好等于某个预设就认回来
        m_updating = true;
        int index = m_model->count() - 1;
        for (int i = 0; i < Checksum::presets().size(); ++i) {
            if (Checksum::presets().at(i).name == m_settings.preset)
                index = i;
        }
        m_model->setCurrentIndex(index);
        m_updating = false;
    }

    Checksum::ByteRange range;
    const bool rangeOk = parseOffset(m_start->text(), 0, &range.start) && parseOffset(m_end->text(), -1, &range.end)
                         && parseOffset(m_excludeTail->text(), 0, &range.excludeTail);
    m_rangeError->setText(rangeOk ? QString() : tr("偏移须为非负整数"));
    if (rangeOk)
        m_settings.range = range;
    updateSummary();
    emit changed();
}

void ChecksumSettingsEditor::outputEdited()
{
    if (m_updating)
        return;
    m_settings.output.base = Checksum::OutputFormat::Base(m_base->currentIndex());
    m_settings.output.bigEndian = m_order->currentIndex() == 0;
    m_settings.output.prefix = m_prefix->isChecked();
    m_settings.output.uppercase = m_uppercase->isChecked();
    emit changed();
}

#include "ui/matcheditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

#include "ui/theme.h"
#include "ui/variablebutton.h"

using Automation::Condition;
using Automation::Extract;

namespace {

// 运算符：下拉框里显示的中文 + 配置里的写法
struct OpItem
{
    const char *text;
    const char *op;
};

const OpItem kOps[] = {
    {QT_TRANSLATE_NOOP("MatchEditor", "存在(取到了就算)"), "exists"},
    {QT_TRANSLATE_NOOP("MatchEditor", "不存在"), "not_exists"},
    {QT_TRANSLATE_NOOP("MatchEditor", "等于"), "=="},
    {QT_TRANSLATE_NOOP("MatchEditor", "不等于"), "!="},
    {QT_TRANSLATE_NOOP("MatchEditor", "包含"), "contains"},
    {QT_TRANSLATE_NOOP("MatchEditor", "不包含"), "not_contains"},
    {QT_TRANSLATE_NOOP("MatchEditor", "大于"), ">"},
    {QT_TRANSLATE_NOOP("MatchEditor", "小于"), "<"},
    {QT_TRANSLATE_NOOP("MatchEditor", "大于等于"), ">="},
    {QT_TRANSLATE_NOOP("MatchEditor", "小于等于"), "<="},
    {QT_TRANSLATE_NOOP("MatchEditor", "匹配正则"), "regex"},
};

bool needsExpected(const QString &op)
{
    return op != QLatin1String("exists") && op != QLatin1String("not_exists");
}

// 只有这几种运算符有"按文字比还是按数值比"的区别
bool comparesValues(const QString &op)
{
    static const QStringList kOps = {"==", "!=", ">", "<", ">=", "<="};
    return kOps.contains(op);
}

} // namespace

namespace {
std::function<QStringList()> &channelNameProvider()
{
    static std::function<QStringList()> provider;
    return provider;
}
} // namespace

void MatchEditor::setChannelNameProvider(const std::function<QStringList()> &provider)
{
    channelNameProvider() = provider;
}

MatchEditor::MatchEditor(QWidget *parent)
    : QWidget(parent)
    , m_form(new QFormLayout(this))
    , m_mode(new QComboBox(this))
    , m_keywordRow(new QWidget(this))
    , m_keyword(new QLineEdit(m_keywordRow))
    , m_extractIgnoreCase(new QCheckBox(tr("忽略大小写"), m_keywordRow))
    , m_position(new QSpinBox(this))
    , m_delimiter(new QLineEdit(this))
    , m_index(new QSpinBox(this))
    , m_offset(new QSpinBox(this))
    , m_length(new QSpinBox(this))
    , m_pattern(new QLineEdit(this))
    , m_path(new QLineEdit(this))
    , m_channel(new QComboBox(this))
    , m_op(new QComboBox(this))
    , m_expected(new VariableField(this))
    , m_compare(new QComboBox(this))
    , m_ignoreCase(new QCheckBox(tr("忽略大小写"), this))
    , m_sample(new QLineEdit(this))
    , m_result(new QLabel(this))
{
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    m_mode->setObjectName(QStringLiteral("matchMode"));
    m_mode->addItem(tr("整行"), "whole_line");
    m_mode->addItem(tr("关键字之后"), "after_keyword");
    m_mode->addItem(tr("按分隔符分段"), "split");
    m_mode->addItem(tr("固定位置"), "fixed");
    m_mode->addItem(tr("正则表达式"), "regex");
    m_mode->addItem(tr("JSON 字段"), "json");
    m_mode->addItem(tr("通道数值"), "channel");
    m_mode->setToolTip(tr("从设备发送的一行中提取需要判断的部分；\n"
                          "「通道数值」不检查文本，而是判断某个通道(设备通道或 function 输出)的值，例如温度 > 80"));
    m_channel->setEditable(true);
    m_channel->setObjectName(QStringLiteral("matchChannel"));
    if (channelNameProvider())
        m_channel->addItems(channelNameProvider()());
    m_channel->setCurrentText(QString());
    m_channel->lineEdit()->setPlaceholderText(tr("通道名，例如 温度"));
    m_channel->setToolTip(tr("按通道列表里显示的名字找。等待和规则每来一帧数据检查一次；\n"
                             "判断和循环结束条件看这个通道最新的有效值"));

    m_keyword->setPlaceholderText(tr("例如 INV Flash CRC"));
    m_keyword->setToolTip(tr("提取关键字之后的内容"));
    m_extractIgnoreCase->setObjectName(QStringLiteral("extractIgnoreCase"));
    auto *keywordLayout = new QHBoxLayout(m_keywordRow);
    keywordLayout->setContentsMargins(0, 0, 0, 0);
    keywordLayout->addWidget(m_keyword, 1);
    keywordLayout->addWidget(m_extractIgnoreCase);

    m_position->setRange(0, 9999);
    m_position->setValue(1);
    m_position->setSpecialValueText(tr("自动(跳过空格和 : =)"));  // 0：老配置的取法
    m_position->setToolTip(tr("关键字后的第 1 个字符为第 1 位，空格、冒号均计入。\n"
                              "例如「INV Flash CRC    :0xb76a」：第 1~4 位是空格，第 5 位是冒号，第 6 位起是 0xb76a\n"
                              "最小值为「自动」：跳过空格和一个 : 或 =，取至行尾"));
    m_delimiter->setPlaceholderText(tr("例如 ,"));
    m_index->setRange(-99, 99);
    m_index->setToolTip(tr("从 0 数起；-1 是最后一段"));
    m_offset->setRange(0, 9999);
    m_offset->setToolTip(tr("从 0 数起：一行的第 1 个字符是第 0 个"));
    m_length->setRange(-1, 9999);
    m_length->setValue(-1);
    m_length->setSpecialValueText(tr("到行尾"));  // 值是 -1(最小值)时显示这几个字
    m_pattern->setFont(mono);
    m_pattern->setPlaceholderText(tr("例如 CRC\\s*:\\s*(0x[0-9a-fA-F]+)"));
    m_pattern->setToolTip(tr("有括号取第一个括号里的，没有括号取整个匹配"));
    m_path->setPlaceholderText(tr("例如 inv.crc"));

    for (const OpItem &item : kOps)
        m_op->addItem(tr(item.text), item.op);
    m_expected->setPlaceholderText(tr("目标值，例如 0x1234"));
    m_compare->addItem(tr("自动"), QString());
    m_compare->addItem(tr("按文本"), "text");
    m_compare->addItem(tr("按数值"), "number");
    m_compare->setToolTip(tr("按数值：0x1234、0X1234、4660 都算相等\n"
                             "自动：大于小于按数值，等于不等于按文字"));
    m_ignoreCase->setObjectName(QStringLiteral("matchIgnoreCase"));

    m_sample->setFont(mono);
    m_sample->setMinimumWidth(320);
    m_sample->setPlaceholderText(tr("粘贴设备返回示例行以测试提取和匹配结果"));
    m_result->setProperty("role", "matchResult");
    m_result->setWordWrap(true);
    m_result->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *conditionRow = new QHBoxLayout;
    conditionRow->setContentsMargins(0, 0, 0, 0);
    conditionRow->addWidget(m_op);
    conditionRow->addWidget(m_expected, 1);
    conditionRow->addWidget(m_compare);
    conditionRow->addWidget(m_ignoreCase);

    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->addRow(tr("取值方式"), m_mode);
    m_form->addRow(tr("关键字"), m_keywordRow);
    m_form->addRow(tr("起始位置"), m_position);
    m_form->addRow(tr("分隔符"), m_delimiter);
    m_form->addRow(tr("段序号"), m_index);
    m_form->addRow(tr("起始字符位置"), m_offset);
    m_form->addRow(tr("截取长度"), m_length);
    m_form->addRow(tr("正则"), m_pattern);
    m_form->addRow(tr("字段路径"), m_path);
    m_form->addRow(tr("通道"), m_channel);
    m_form->addRow(tr("条件"), conditionRow);
    m_form->addRow(tr("测试"), m_sample);
    m_form->addRow(QString(), m_result);

    // 改了任何一项都刷新。textChanged 这些信号带参数，refresh() 不要参数也能连：Qt 会把多出来的参数丢掉
    connect(m_expected, &VariableField::textChanged, this, &MatchEditor::refresh);
    for (QLineEdit *edit : {m_keyword, m_delimiter, m_pattern, m_path, m_sample})
        connect(edit, &QLineEdit::textChanged, this, &MatchEditor::refresh);
    for (QComboBox *box : {m_mode, m_op, m_compare})
        connect(box, &QComboBox::currentIndexChanged, this, &MatchEditor::refresh);
    connect(m_channel, &QComboBox::currentTextChanged, this, &MatchEditor::refresh);
    for (QSpinBox *spin : {m_index, m_offset, m_length, m_position})
        connect(spin, &QSpinBox::valueChanged, this, &MatchEditor::refresh);
    connect(m_ignoreCase, &QCheckBox::toggled, this, &MatchEditor::refresh);
    connect(m_extractIgnoreCase, &QCheckBox::toggled, this, &MatchEditor::refresh);

    refresh();
}

void MatchEditor::setValue(const Extract &extract, const Condition &condition)
{
    // 借 toJson 拿到配置里的写法(模式名、运算符名)，跟下拉框里存的数据对上
    const QJsonObject e = extract.toJson();
    const QJsonObject c = condition.toJson();
    m_mode->setCurrentIndex(qMax(0, m_mode->findData(e.value("mode").toString())));
    m_keyword->setText(extract.keyword);
    m_extractIgnoreCase->setChecked(!extract.caseSensitive);
    m_regexCaseSensitive = extract.caseSensitive;
    m_position->setValue(extract.position);
    m_delimiter->setText(extract.delimiter);
    m_index->setValue(extract.index);
    m_offset->setValue(extract.offset);
    m_length->setValue(extract.length);
    m_pattern->setText(extract.pattern);
    m_path->setText(extract.path);
    m_channel->setCurrentText(extract.channel);
    m_op->setCurrentIndex(qMax(0, m_op->findData(c.value("op").toString())));
    m_expected->setText(condition.expected);
    m_compare->setCurrentIndex(qMax(0, m_compare->findData(c.value("compare").toString())));
    m_ignoreCase->setChecked(!condition.caseSensitive);
    refresh();
}

bool MatchEditor::value(Extract *extract, Condition *condition, QString *error) const
{
    // 拼成跟配置文件一样的 JSON，再用引擎自己的 fromJson 读一遍：
    // 校验规则只写一份(引擎里)，界面不用再抄一遍"什么情况算填错"
    const QString mode = m_mode->currentData().toString();
    QJsonObject e{{"mode", mode}};
    if (mode == QLatin1String("after_keyword")) {
        e.insert("keyword", m_keyword->text());
        e.insert("position", m_position->value());
        e.insert("length", m_length->value());
        if (m_extractIgnoreCase->isChecked())
            e.insert("caseSensitive", false);
    } else if (mode == QLatin1String("split")) {
        e.insert("delimiter", m_delimiter->text());
        e.insert("index", m_index->value());
    } else if (mode == QLatin1String("fixed")) {
        e.insert("offset", m_offset->value());
        e.insert("length", m_length->value());
    } else if (mode == QLatin1String("regex")) {
        e.insert("pattern", m_pattern->text());
        if (!m_regexCaseSensitive)
            e.insert("caseSensitive", false);
    } else if (mode == QLatin1String("json")) {
        e.insert("path", m_path->text());
    } else if (mode == QLatin1String("channel")) {
        e.insert("channel", m_channel->currentText());
    }

    const QString op = m_op->currentData().toString();
    QJsonObject c{{"op", op}};
    if (needsExpected(op))
        c.insert("expected", m_expected->text());
    if (comparesValues(op) && !m_compare->currentData().toString().isEmpty())
        c.insert("compare", m_compare->currentData().toString());
    if (needsExpected(op) && mode != QLatin1String("channel") && m_ignoreCase->isChecked())
        c.insert("caseSensitive", false);

    Extract parsedExtract;
    Condition parsedCondition;
    if (!Extract::fromJson(e, parsedExtract, error) || !Condition::fromJson(c, parsedCondition, error))
        return false;
    if (extract)
        *extract = parsedExtract;
    if (condition)
        *condition = parsedCondition;
    return true;
}

void MatchEditor::setVariables(const Automation::Variables &variables)
{
    m_variables = variables;
    m_expected->setVariables(variables);
    refresh();
}

void MatchEditor::setSampleLine(const QString &line)
{
    m_sample->setText(line);
}

void MatchEditor::refresh()
{
    // 只显示当前取值方式要填的项。setRowVisible：Qt 6.4 起有，整行(标签 + 输入框)一起藏
    const QString mode = m_mode->currentData().toString();
    const bool keyword = mode == QLatin1String("after_keyword");
    m_form->setRowVisible(m_keywordRow, keyword);
    m_form->setRowVisible(m_position, keyword);
    m_form->setRowVisible(m_delimiter, mode == QLatin1String("split"));
    m_form->setRowVisible(m_index, mode == QLatin1String("split"));
    m_form->setRowVisible(m_offset, mode == QLatin1String("fixed"));
    // 取几位：固定位置要填；关键字后面按位置取时要填，「自动」时取到行尾，不用填
    m_form->setRowVisible(m_length, mode == QLatin1String("fixed") || (keyword && m_position->value() > 0));
    m_form->setRowVisible(m_pattern, mode == QLatin1String("regex"));
    m_form->setRowVisible(m_path, mode == QLatin1String("json"));
    const bool channel = mode == QLatin1String("channel");
    m_form->setRowVisible(m_channel, channel);
    m_sample->setPlaceholderText(channel ? tr("输入通道值进行测试，例如 85")
                                         : tr("把设备发的一行粘贴到这里，看取到什么"));

    const QString op = m_op->currentData().toString();
    m_expected->setVisible(needsExpected(op));
    m_compare->setVisible(comparesValues(op));
    m_ignoreCase->setVisible(needsExpected(op) && !channel && m_compare->currentData().toString() != QLatin1String("number"));
    m_expected->setPlaceholderText(op == QLatin1String("regex") ? tr("正则表达式")
                                   : channel                    ? tr("目标值，例如 80")
                                                                : tr("目标值，例如 0x1234"));

    // 试一下
    QString text;
    QString state;  // 样式表按它换颜色：ok 绿、no 灰、error 红
    Extract extract;
    Condition condition;
    QString error;
    if (!value(&extract, &condition, &error)) {
        text = error;
        state = QStringLiteral("error");
    } else if (!m_sample->text().isEmpty()) {
        // 目标值里有变量：换成现在的值再试(跟运行时一样)
        QStringList missing;
        condition.expected = Automation::expandVariables(condition.expected, m_variables, &missing);
        // 通道数值：「试一下」里填的就是通道的值
        const std::optional<QString> got = extract.isChannel()
                                               ? std::optional<QString>(m_sample->text().trimmed())
                                               : Automation::extract(extract, m_sample->text());
        const Automation::Evaluation result = Automation::evaluate(condition, got);
        const QString gotText = got ? tr("取到 \"%1\"").arg(*got) : tr("未提取到");
        if (result.matched) {
            text = tr("%1 → 满足").arg(gotText);
            state = QStringLiteral("ok");
        } else {
            text = result.reason.isEmpty() ? tr("%1 → 不满足").arg(gotText)
                                           : tr("%1 → 不满足(%2)").arg(gotText, result.reason);
            state = result.invalid ? QStringLiteral("error") : QStringLiteral("no");
        }
    }
    m_result->setText(text);
    m_result->setVisible(!text.isEmpty());
    m_result->setProperty("state", state);
    Theme::repolish(m_result);

    emit changed();
}

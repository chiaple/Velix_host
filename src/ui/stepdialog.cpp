#include "ui/stepdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

#include "automation/describe.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "ui/lineending.h"
#include "ui/matcheditor.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/variablebutton.h"

using Automation::Flow;
using Automation::Step;

namespace {

// 毫秒数的输入框：右边带 " ms"
QSpinBox *msSpin(int value, int minimum, QWidget *parent)
{
    auto *spin = new QSpinBox(parent);
    spin->setRange(minimum, 3600000);
    spin->setSingleStep(100);
    spin->setSuffix(QStringLiteral(" ms"));
    spin->setValue(value);
    return spin;
}

} // namespace

StepDialog::StepDialog(const Step &step, const QList<Flow> &flows, const QString &selfId, const CommandStore *commands,
                       const FileStore *files, const Automation::Variables &variables,
                       const QHash<QString, QString> &variableKinds, QWidget *parent)
    : QDialog(parent)
    , m_step(step)
    , m_commands(commands)
    , m_form(new QFormLayout(this))
    , m_id(new QLineEdit(step.id, this))
    , m_error(new QLabel(this))
    , m_buttons(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this))
{
    setWindowTitle(tr("%1步骤").arg(Automation::stepTypeTitle(step.type)));
    m_variables = variables;
    m_id->setPlaceholderText(tr("可以不填；写了会显示在运行日志里，比如「等握手」"));
    m_id->setMinimumWidth(340);  // 对话框跟着内容定大小，给输入框一个最小宽度，免得提示文字被截掉

    switch (step.type) {
    case Step::Type::Send: {
        m_source = new QComboBox(this);
        m_source->addItem(tr("直接写内容"));
        m_source->addItem(tr("用「指令」标签里的指令"));
        m_command = new QComboBox(this);
        for (int i = 0; commands && i < commands->count(); ++i)
            m_command->addItem(commands->at(i).name, commands->at(i).id);  // 显示名字，背后存编号
        m_content = new QLineEdit(step.inlineCommand.content, this);
        m_content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_format = new QComboBox(this);
        m_format->addItem(tr("文本"));
        m_format->addItem(tr("十六进制"));
        m_format->setCurrentIndex(step.inlineCommand.format == Command::Format::Hex ? 1 : 0);
        m_ending = new QComboBox(this);
        LineEnding::populate(m_ending, step.inlineCommand.lineEnding);
        m_preview = new QLabel(this);
        m_preview->setProperty("role", "commandContent");
        m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_preview->setWordWrap(true);

        const int index = commands ? commands->indexOf(step.command) : -1;
        if (!step.command.isEmpty()) {
            m_source->setCurrentIndex(1);
            if (index >= 0)
                m_command->setCurrentIndex(index);
        }

        m_form->addRow(tr("发什么"), m_source);
        m_form->addRow(tr("指令"), m_command);
        m_contentRow = new QHBoxLayout;  // 内容 + 「变量」按钮
        auto *contentRow = m_contentRow;
        contentRow->setContentsMargins(0, 0, 0, 0);
        contentRow->addWidget(m_content, 1);
        auto *contentVariable = new VariableButton(m_content, this);
        contentVariable->setVariables(variables, variableKinds);
        contentRow->addWidget(contentVariable);
        m_form->addRow(tr("内容"), contentRow);
        m_form->addRow(tr("格式"), m_format);
        m_form->addRow(tr("行尾"), m_ending);
        m_form->addRow(QString(), m_preview);
        connect(m_source, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_command, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_content, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_format, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_ending, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Wait:
    case Step::Type::If: {
        m_match = new MatchEditor(this);
        m_match->setVariables(variables, variableKinds);
        m_match->setValue(step.extract, step.condition);
        connect(m_match, &MatchEditor::changed, this, &StepDialog::refresh);
        if (step.type == Step::Type::If) {
            auto *note = new QLabel(tr("判断的是上一个「等待」步骤等到的那一行。\n"
                                       "满足 / 不满足时做什么，在流程编辑窗口里这一步下面添加"),
                                    this);
            note->setProperty("role", "commandContent");
            m_form->addRow(note);
            m_form->addRow(m_match);
            break;
        }
        m_timeout = msSpin(step.timeoutMs, 1, this);
        m_retries = new QSpinBox(this);
        m_retries->setRange(0, 99);
        m_retries->setSuffix(tr(" 次"));
        m_retries->setValue(step.retries);
        m_resend = new QCheckBox(tr("重试前把上一次发送的内容再发一遍"), this);
        m_resend->setChecked(step.resendOnRetry);
        m_onTimeout = new QComboBox(this);
        m_onTimeout->addItem(tr("流程失败"));
        m_onTimeout->addItem(tr("记一笔，继续往下"));
        m_onTimeout->setCurrentIndex(step.continueOnTimeout ? 1 : 0);

        m_form->addRow(m_match);
        m_form->addRow(tr("超时"), m_timeout);
        m_form->addRow(tr("超时后重试"), m_retries);
        m_form->addRow(QString(), m_resend);
        m_form->addRow(tr("都没等到"), m_onTimeout);
        connect(m_timeout, &QSpinBox::valueChanged, this, &StepDialog::refresh);
        connect(m_retries, &QSpinBox::valueChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Delay:
        m_ms = msSpin(step.ms, 0, this);
        m_form->addRow(tr("延时"), m_ms);
        break;
    case Step::Type::Log:
    case Step::Type::Return: {  // 大括号：这个分支里声明了变量，不加的话后面的 case 会跳过它们的初始化
        if (step.type == Step::Type::Return) {
            m_success = new QComboBox(this);
            m_success->addItem(tr("成功"));
            m_success->addItem(tr("失败"));
            m_success->setCurrentIndex(step.success ? 0 : 1);
            m_form->addRow(tr("结果"), m_success);
        }
        m_message = new QLineEdit(step.message, this);
        m_message->setPlaceholderText(step.type == Step::Type::Log ? tr("写进运行日志的话") : tr("可以不填，比如「CRC 不对」"));
        auto *messageRow = new QHBoxLayout;
        messageRow->setContentsMargins(0, 0, 0, 0);
        messageRow->addWidget(m_message, 1);
        auto *messageVariable = new VariableButton(m_message, this);
        messageVariable->setVariables(variables, variableKinds);
        messageRow->addWidget(messageVariable);
        m_form->addRow(step.type == Step::Type::Log ? tr("内容") : tr("说明"), messageRow);
        connect(m_message, &QLineEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Call: {
        m_flow = new QComboBox(this);
        for (const Flow &flow : flows) {
            if (flow.id != selfId)  // 自己调用自己会没完没了，不放进来
                m_flow->addItem(flow.name, flow.id);
        }
        m_flow->setCurrentIndex(qMax(0, m_flow->findData(step.flow)));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("这个流程也跟着失败"));
        m_onFail->addItem(tr("记一笔，继续往下"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        m_form->addRow(tr("调用流程"), m_flow);
        m_form->addRow(tr("子流程失败时"), m_onFail);
        break;
    }
    case Step::Type::Transfer: {
        m_file = new QComboBox(this);
        bool matched = false;  // 已经按编号 / 名字选中了，后面的标签、变量就不再抢
        for (int i = 0; files && i < files->count(); ++i) {
            const FileEntry &file = files->at(i);
            m_file->addItem(tr("%1  ·  %2").arg(file.name, file.options.describe()), file.id);
            if (!matched && (file.id == step.file || file.name == step.file)) {
                m_file->setCurrentIndex(i);
                matched = true;
            }
        }
        // 文件后面是标签：选了标签，运行时传带这个标签的文件(有好几个带同一个标签会报错)
        const QStringList tags = files ? files->allTags() : QStringList();
        for (const QString &tag : tags) {
            m_file->addItem(tr("标签 %1").arg(tag), tag);
            if (!matched && step.file == tag) {
                m_file->setCurrentIndex(m_file->count() - 1);
                matched = true;
            }
        }
        // 再后面是变量：选了变量，运行时按变量的值(标签或文件名)去文件区找。
        // 文件区里的固件按 CRC 打标签(或者命名)，改一下变量就换了要传的固件
        for (auto it = variables.cbegin(); it != variables.cend(); ++it) {
            const QString reference = QStringLiteral("${%1}").arg(it.key());
            // 绑定文件的变量写明是哪种；普通文本变量的值也可以是文件名或标签
            const QString kind = variableKinds.value(it.key(), tr("文本"));
            m_file->addItem(tr("变量 %1  ·  %2「%3」").arg(it.key(), kind, it.value()), reference);
            if (step.file == reference)
                m_file->setCurrentIndex(m_file->count() - 1);
        }
        m_ownOptions = new QCheckBox(tr("这一步单独设传输方式(不勾就用文件区里设好的)"), this);
        m_ownOptions->setChecked(step.ownTransferOptions);
        m_transfer = new TransferOptionsEditor(this);
        m_transfer->setValue(step.transferOptions);
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记一笔，继续往下"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("XMODEM / YMODEM 会自己等设备发 'C' 再开始，前面不用加「等待」"), this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);

        m_form->addRow(tr("文件"), m_file);
        m_form->addRow(QString(), m_ownOptions);
        m_form->addRow(m_transfer);
        m_form->addRow(tr("传输失败时"), m_onFail);
        m_form->addRow(note);
        connect(m_file, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_ownOptions, &QCheckBox::toggled, this, &StepDialog::refresh);
        connect(m_transfer, &TransferOptionsEditor::changed, this, &StepDialog::refresh);
        break;
    }
    }

    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    m_buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    m_form->addRow(tr("备注名"), m_id);
    m_form->addRow(m_error);
    m_form->addRow(m_buttons);
    m_form->setSizeConstraint(QLayout::SetFixedSize);  // 显示的项变多变少时，对话框跟着变大变小
    setMinimumWidth(460);

    refresh();
}

QJsonObject StepDialog::buildJson() const
{
    // 从原来那一步的配置开始改：判断步骤的 then / else 分支就原样带上了
    QJsonObject json = m_step.toJson();
    const QString id = m_id->text().trimmed();
    if (id.isEmpty())
        json.remove("id");
    else
        json.insert("id", id);

    switch (m_step.type) {
    case Step::Type::Send:
        for (const char *key : {"command", "data", "format", "lineEnding"})
            json.remove(QLatin1String(key));
        if (m_source->currentIndex() == 1) {
            json.insert("command", m_command->currentData().toString());
        } else {
            json.insert("data", m_content->text());
            if (m_format->currentIndex() == 1)
                json.insert("format", "hex");
            else
                json.insert("lineEnding", QString::fromLatin1(m_ending->currentData().toByteArray()));
        }
        break;
    case Step::Type::Wait:
    case Step::Type::If: {
        Automation::Extract extract;
        Automation::Condition condition;
        if (m_match->value(&extract, &condition, nullptr)) {
            json.insert("extract", extract.toJson());
            json.insert("condition", condition.toJson());
        }
        if (m_step.type == Step::Type::If)
            break;
        json.insert("timeoutMs", m_timeout->value());
        json.insert("retries", m_retries->value());
        json.insert("resend", m_resend->isChecked());
        json.insert("onTimeout", m_onTimeout->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Delay:
        json.insert("ms", m_ms->value());
        break;
    case Step::Type::Log:
        json.insert("message", m_message->text());
        break;
    case Step::Type::Return:
        json.insert("result", m_success->currentIndex() == 0 ? "success" : "fail");
        json.insert("message", m_message->text());
        break;
    case Step::Type::Call:
        json.insert("flow", m_flow->currentData().toString());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    case Step::Type::Transfer:
        json.insert("file", m_file->currentData().toString());
        if (m_ownOptions->isChecked())
            json.insert("transfer", m_transfer->value().toJson());
        else
            json.remove("transfer");
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    return json;
}

void StepDialog::refresh()
{
    QString error;

    if (m_step.type == Step::Type::Send) {
        const bool useCommand = m_source->currentIndex() == 1;
        const bool hex = m_format->currentIndex() == 1;
        m_form->setRowVisible(m_command, useCommand);
        m_form->setRowVisible(m_contentRow, !useCommand);  // 内容那一行是个布局(输入框 + 变量按钮)
        m_form->setRowVisible(m_format, !useCommand);
        m_form->setRowVisible(m_ending, !useCommand && !hex);  // 十六进制按写的字节原样发，不加行尾
        m_content->setPlaceholderText(hex ? tr("比如 AA 55 01") : tr("比如 f"));
        if (useCommand && m_command->count() == 0)
            error = tr("「指令」标签里还没有指令，先去那里新建，或者选「直接写内容」");
        else if (!useCommand && m_content->text().isEmpty())
            error = tr("填要发送的内容");
    }
    if (m_step.type == Step::Type::Call && m_flow->count() == 0)
        error = tr("还没有别的流程可以调用，先新建一个");
    if (m_step.type == Step::Type::Transfer) {
        m_transfer->setVisible(m_ownOptions->isChecked());
        if (m_file->count() == 0)
            error = tr("文件区里还没有文件，先到「文件」标签添加");
    }
    if (m_match && error.isEmpty())
        m_match->value(nullptr, nullptr, &error);

    // 上面那些常见的先用好懂的话说；其余交给引擎自己的检查
    Step parsed;
    if (error.isEmpty() && !Step::fromJson(buildJson(), parsed, tr("这一步"), &error))
        parsed = Step();
    if (error.isEmpty())
        m_step = parsed;

    // 发送：显示实际发哪些字节，"f" 和 "f\r\n" 对设备来说不一样
    if (m_preview) {
        m_preview->clear();
        if (error.isEmpty() && parsed.command.isEmpty()) {
            // 内容里有变量：按变量现在的值算实际发什么(运行时也是这样换)
            Command expanded = parsed.inlineCommand;
            QStringList missing;
            expanded.content = Automation::expandVariables(expanded.content, m_variables, &missing);
            const QByteArray bytes = expanded.payload();
            m_preview->setText(tr("实际发送 %1 字节：%2").arg(bytes.size()).arg(QString::fromLatin1(bytes.toHex(' ').toUpper())));
        }
        m_preview->setVisible(!m_preview->text().isEmpty());
    }

    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(error.isEmpty());
}

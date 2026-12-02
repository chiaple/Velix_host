#include "ui/flowdialog.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

#include "automation/describe.h"
#include "data/filestore.h"
#include "ui/stepdialog.h"
#include "ui/theme.h"
#include "ui/variablebutton.h"

using Automation::Flow;
using Automation::Step;

namespace {

constexpr int kBranchIndent = 24;  // 分支里的步骤往右缩进多少

QToolButton *cardButton(const QString &iconName, int iconSize, const QString &tip, QWidget *parent,
                        const QString &hoverColorKey = QString())
{
    auto *button = new QToolButton(parent);
    button->setAutoRaise(true);
    Theme::setButtonIcon(button, iconName, QStringLiteral("iconText"), iconSize, hoverColorKey);
    button->setToolTip(tip);
    return button;
}

// 分支的小标题：「满足时」「不满足时」
QLabel *branchTitle(const QString &text)
{
    auto *label = new QLabel(text);
    label->setProperty("role", "sectionTitle");
    return label;
}

} // namespace

FlowDialog::FlowDialog(const Flow &flow, const QList<Flow> &allFlows, const CommandStore *commands,
                       const FileStore *files, const Automation::Variables &variables, Apply apply, QWidget *parent)
    : QDialog(parent)
    , m_flow(flow)
    , m_allFlows(allFlows)
    , m_commands(commands)
    , m_files(files)
    , m_variables(variables)
    , m_apply(std::move(apply))  // std::move：把 apply 里装的东西直接挪过来，不再复制一份
    , m_name(new QLineEdit(flow.name, this))
    , m_list(nullptr)
    , m_listLayout(new QVBoxLayout)
    , m_error(new QLabel(this))
{
    setWindowTitle(tr("编辑流程"));
    resize(680, 600);

    m_name->setPlaceholderText(tr("例如 上电检查"));
    auto *idLabel = new QLabel(tr("编号 %1").arg(flow.id), this);
    idLabel->setProperty("role", "commandContent");
    idLabel->setToolTip(tr("规则和子流程调用按编号查找此流程，因此编号保持不变；名称可自由修改"));

    auto *header = new QFormLayout;
    auto *nameRow = new QHBoxLayout;
    nameRow->addWidget(m_name, 1);
    nameRow->addWidget(idLabel);
    header->addRow(tr("名称"), nameRow);

    // 卡片多了能上下滚
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *holder = new QWidget;
    auto *holderLayout = new QVBoxLayout(holder);
    holderLayout->setContentsMargins(0, 0, 0, 0);
    holderLayout->addLayout(m_listLayout);
    holderLayout->addStretch();
    scroll->setWidget(holder);

    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &FlowDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(header);
    layout->addWidget(scroll, 1);
    layout->addWidget(m_error);
    layout->addWidget(buttons);

    rebuild();
}

// 步骤一有变化就把所有卡片整个重做(跟指令列表一样)，几十步以内很快，比逐张增删简单
void FlowDialog::rebuild()
{
    if (m_list) {
        m_list->hide();
        m_list->deleteLater();  // 正在点的按钮就在旧卡片里，等这次点击处理完再删
    }
    m_list = new QWidget;
    auto *layout = new QVBoxLayout(m_list);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    addStepList(&m_flow.steps, QString(), layout);
    m_listLayout->addWidget(m_list);
}

void FlowDialog::addStepList(std::vector<Step> *steps, const QString &numberPrefix, QVBoxLayout *layout)
{
    for (int i = 0; i < int(steps->size()); ++i) {
        const QString number = numberPrefix + QString::number(i + 1);
        layout->addWidget(createStepCard(steps, i, number));

        Step &step = (*steps)[i];
        if (step.type == Step::Type::Repeat) {
            // 循环：下面缩进放循环里的步骤 + 添加按钮
            auto *body = new QWidget;
            auto *bodyLayout = new QVBoxLayout(body);
            bodyLayout->setContentsMargins(kBranchIndent, 0, 0, 4);
            bodyLayout->setSpacing(6);
            bodyLayout->addWidget(branchTitle(tr("循环体")));
            addStepList(&step.repeatSteps, number + QStringLiteral("."), bodyLayout);
            bodyLayout->addWidget(createAddButton(&step.repeatSteps), 0, Qt::AlignLeft);
            layout->addWidget(body);
            continue;
        }
        if (step.type != Step::Type::If)
            continue;
        // 判断：下面缩进放两个分支，各自一串步骤 + 添加按钮
        auto *branches = new QWidget;
        auto *branchLayout = new QVBoxLayout(branches);
        branchLayout->setContentsMargins(kBranchIndent, 0, 0, 4);
        branchLayout->setSpacing(6);
        branchLayout->addWidget(branchTitle(tr("满足时")));
        addStepList(&step.thenSteps, number + QStringLiteral("."), branchLayout);
        branchLayout->addWidget(createAddButton(&step.thenSteps), 0, Qt::AlignLeft);
        branchLayout->addWidget(branchTitle(tr("不满足时")));
        addStepList(&step.elseSteps, number + QStringLiteral("."), branchLayout);
        branchLayout->addWidget(createAddButton(&step.elseSteps), 0, Qt::AlignLeft);
        layout->addWidget(branches);
    }
    if (numberPrefix.isEmpty())
        layout->addWidget(createAddButton(steps), 0, Qt::AlignLeft);  // 分支的添加按钮上面已经放了
}

// 一张卡片：编号、类型、内容，右边 ↑ ↓ ⚙ ✕。
// lambda 里记的是"哪一串步骤(指针) + 第几个"，点按钮时按它找到这一步；
// 改完马上 rebuild，所以这些指针只会在卡片还有效的时候用到
QWidget *FlowDialog::createStepCard(std::vector<Step> *steps, int index, const QString &number)
{
    const Step &step = (*steps)[index];

    auto *card = new QFrame;
    card->setProperty("role", "commandRow");

    auto *numberLabel = new QLabel(number, card);
    numberLabel->setProperty("role", "commandContent");
    numberLabel->setMinimumWidth(28);
    auto *type = new QLabel(Automation::stepTypeTitle(step.type), card);
    type->setProperty("role", "commandTag");
    type->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    QString text = Automation::describeStep(step, m_commands, &m_allFlows, m_files);
    if (!step.id.isEmpty())
        text = QStringLiteral("%1 · %2").arg(step.id, text);
    // 说明里的 ${变量} 显示成强调色的变量名加现在的值(富文本)，不用看一串 ${...}
    auto *content = new QLabel(variablesRichText(text, m_variables), card);
    content->setTextFormat(Qt::RichText);
    // 太长就换行显示，卡片跟着变高；水平方向设成 Ignored，长文字不会把窗口撑宽。
    // 换行的 QLabel 按"给多宽就算出要多高"(heightForWidth)排版，网格布局会照这个高度给它留地方
    content->setWordWrap(true);
    content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *up = cardButton(QStringLiteral("arrow-up"), 13, tr("上移"), card);
    auto *down = cardButton(QStringLiteral("arrow-down"), 13, tr("下移"), card);
    auto *edit = cardButton(QStringLiteral("settings"), 13, tr("修改"), card);
    auto *remove = cardButton(QStringLiteral("close"), 11, tr("删除"), card, QStringLiteral("danger"));
    remove->setObjectName(QStringLiteral("closeButton"));
    up->setEnabled(index > 0);
    down->setEnabled(index + 1 < int(steps->size()));

    connect(up, &QToolButton::clicked, this, [this, steps, index] {
        std::swap((*steps)[index], (*steps)[index - 1]);
        rebuild();
    });
    connect(down, &QToolButton::clicked, this, [this, steps, index] {
        std::swap((*steps)[index], (*steps)[index + 1]);
        rebuild();
    });
    connect(edit, &QToolButton::clicked, this, [this, steps, index] {
        if (editStep((*steps)[index]))
            rebuild();
    });
    connect(remove, &QToolButton::clicked, this, [this, steps, index] {
        steps->erase(steps->begin() + index);  // 判断步骤连同两个分支一起删
        rebuild();
    });

    auto *grid = new QGridLayout(card);
    grid->setContentsMargins(10, 6, 6, 6);
    grid->setHorizontalSpacing(8);
    grid->addWidget(numberLabel, 0, 0);
    grid->addWidget(type, 0, 1, Qt::AlignVCenter);
    grid->addWidget(content, 0, 2);
    grid->setColumnStretch(2, 1);
    grid->addWidget(up, 0, 3);
    grid->addWidget(down, 0, 4);
    grid->addWidget(edit, 0, 5);
    grid->addWidget(remove, 0, 6);
    return card;
}

// 「＋ 添加步骤」，点开是步骤类型的菜单
QWidget *FlowDialog::createAddButton(std::vector<Step> *steps)
{
    auto *button = new QPushButton(tr("＋ 添加步骤"));
    button->setProperty("size", "small");
    auto *menu = new QMenu(button);
    const std::pair<Step::Type, QString> types[] = {
        {Step::Type::Send, tr("发送 —— 发一条命令")},
        {Step::Type::ChannelSend, tr("通道发送 —— 启动、停止或发送一次当前值")},
        {Step::Type::Wait, tr("等待 —— 等设备回一行满足条件的数据，或者一串字节(二进制应答)")},
        {Step::Type::Delay, tr("延时")},
        {Step::Type::If, tr("判断 —— 按等到的那一行(或者变量)分两路")},
        {Step::Type::Repeat, tr("循环 —— 里面的步骤执行几遍，或者执行到满足条件")},
        {Step::Type::Goto, tr("跳转 —— 跳到流程里的某一步")},
        {Step::Type::Set, tr("设变量 —— 运行中给变量赋值，后面用 ${名字} 取")},
        {Step::Type::Transfer, tr("传输文件 —— XMODEM / YMODEM / 原样发送文件区里的文件")},
        {Step::Type::Call, tr("调用 —— 执行另一个流程")},
        {Step::Type::Log, tr("日志 —— 在终端写一句话")},
        {Step::Type::Sound, tr("提示音 —— 播放声音，例如在流程完成时提醒")},
        {Step::Type::Notify, tr("提示 —— 弹一个提示框，可以等你点「继续」")},
        {Step::Type::Record, tr("记录到表格 —— 往 CSV 追加一行(序列号、读到的值、结果)")},
        {Step::Type::Run, tr("运行程序 —— 调用电脑上的程序或脚本，并等待其运行结束")},
        {Step::Type::Http, tr("HTTP 请求 —— 把结果传给服务器(MES)，或者取参数")},
        {Step::Type::Script, tr("运行脚本 —— 写一段 JavaScript 处理复杂的判断、解析")},
        {Step::Type::Return, tr("返回 —— 结束这个流程，成功或失败")},
    };
    for (const auto &[type, text] : types) {  // 结构化绑定(C++17)：把 pair 的两个成员直接拆成两个变量
        connect(menu->addAction(text), &QAction::triggered, this, [this, steps, type = type] { addStep(steps, type); });
    }
    button->setMenu(menu);
    return button;
}

void FlowDialog::addStep(std::vector<Step> *steps, Step::Type type)
{
    // 新步骤的默认值：尽量填成"直接能用"的样子
    Step step;
    step.type = type;
    switch (type) {
    case Step::Type::Wait:
        step.condition.op = Automation::Condition::Op::Contains;
        break;
    case Step::Type::Delay:
        step.ms = 500;
        break;
    case Step::Type::Run:
        step.timeoutMs = 60000;
        break;
    case Step::Type::Script:
        step.code = QStringLiteral("log(line);");
        break;
    case Step::Type::Http:
        step.timeoutMs = 10000;
        break;
    case Step::Type::Record:
        step.file = QStringLiteral("测试记录.csv");
        step.columns = {{tr("结果"), tr("通过")}};
        break;
    case Step::Type::Repeat:
        step.times = 3;
        break;
    case Step::Type::Transfer:
        if (m_files && m_files->count() > 0)
            step.file = m_files->at(0).id;
        break;
    case Step::Type::Call:
        for (const Flow &flow : std::as_const(m_allFlows)) {
            if (flow.id != m_flow.id) {
                step.flow = flow.id;
                break;
            }
        }
        break;
    default:
        break;
    }
    if (!editStep(step))
        return;
    steps->push_back(step);
    rebuild();
}

bool FlowDialog::editStep(Step &step)
{
    // 跳转能选的目标：流程里所有起了备注名的步骤；能插入的变量还要加上运行中赋值的
    QStringList ids;
    std::function<void(const std::vector<Step> &)> collect = [&](const std::vector<Step> &steps) {
        for (const Step &item : steps) {
            if (!item.id.isEmpty() && !ids.contains(item.id))
                ids.append(item.id);
            collect(item.thenSteps);
            collect(item.elseSteps);
            collect(item.repeatSteps);
        }
    };
    collect(m_flow.steps);
    StepDialog dialog(step, m_allFlows, m_flow.id, m_commands, m_files, m_variables, this, ids,
                      Automation::runtimeVariableNames(m_flow.steps));
    if (dialog.exec() != QDialog::Accepted)
        return false;
    step = dialog.step();
    return true;
}

void FlowDialog::save()
{
    m_flow.name = m_name->text().trimmed().isEmpty() ? m_flow.id : m_name->text().trimmed();
    const QStringList problems = m_apply(m_flow);
    if (problems.isEmpty()) {
        accept();
        return;
    }
    m_error->setText(problems.join('\n'));
    m_error->show();
}

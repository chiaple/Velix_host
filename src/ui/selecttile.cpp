#include "ui/selecttile.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "ui/helptext.h"
#include "ui/lineending.h"
#include "ui/theme.h"

SelectTile::SelectTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_box(new QComboBox(this))
    , m_label(new QLabel(this))
    , m_text(tr("模式"))
{
    m_label->setProperty("role", "switchText");  // 跟开关控件旁边的字同一种样式
    m_box->setObjectName(QStringLiteral("selectBox"));
    m_box->setMinimumWidth(80);
    m_box->installEventFilter(this);
    // activated：只有用户亲手选的才发(程序里 setCurrentIndex 不发)，正好用来区分「用户选的」和「跟着通道变的」
    connect(m_box, &QComboBox::activated, this, &SelectTile::activated);

    auto *content = new QWidget(this);
    auto *layout = new QHBoxLayout(content);
    layout->setContentsMargins(8, 0, 8, 0);
    layout->setSpacing(12);
    layout->addWidget(m_label);
    layout->addWidget(m_box, 1);

    enableSettings();
    setContent(content);

    // 跟着通道走时每秒看 10 次通道的值（仅可见时运行），跟开关控件一样
    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &SelectTile::refreshFromChannel);
    rebuild();
}

void SelectTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refreshFromChannel();
    if (m_timer)
        m_timer->start();
}

void SelectTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

void SelectTile::rebuild()
{
    const QSignalBlocker blocker(m_box);
    m_box->clear();
    for (const Option &option : m_options)
        m_box->addItem(option.text.isEmpty() ? QString::number(option.value) : option.text);
    m_box->setPlaceholderText(m_options.isEmpty() ? tr("单击添加选项") : tr("请选择"));
    m_label->setText(m_text);
    m_label->setVisible(!m_text.isEmpty());
    show(m_current);
}

void SelectTile::show(int index)
{
    m_current = index >= 0 && index < m_options.size() ? index : -1;
    const QSignalBlocker blocker(m_box);
    m_box->setCurrentIndex(m_current);
    if (m_options.isEmpty()) {
        m_box->setToolTip(tr("尚无选项，单击进行设置"));
    } else if (m_current < 0) {
        m_box->setToolTip(tr("选一项，发送它对应的命令"));
    } else {
        const Option &option = m_options.at(m_current);
        m_box->setToolTip(option.command.isEmpty() ? tr("这一项没有设置命令")
                                                   : tr("选这一项时发送 %1").arg(option.command));
    }
}

bool SelectTile::operate(const QJsonValue &value, QString *error)
{
    int index = -1;
    const QString text = value.isString() ? value.toString().trimmed() : QString();
    for (int i = 0; i < m_options.size() && !text.isEmpty(); ++i) {
        if (m_options.at(i).text.compare(text, Qt::CaseInsensitive) == 0)
            index = i;
    }
    if (index < 0) {
        bool isNumber = value.isDouble();
        const int number = isNumber ? value.toInt(-1) : text.toInt(&isNumber);
        if (isNumber)
            index = number;
    }
    if (index < 0 || index >= m_options.size()) {
        QStringList names;
        for (const Option &option : std::as_const(m_options))
            names.append(option.text);
        if (error) *error = tr("「%1」没有这一项，可选：%2").arg(title(), names.join(QStringLiteral("、")));
        return false;
    }
    activated(index);
    return true;
}

void SelectTile::setAutomationStore(Automation::AutomationStore *store)
{
    m_automation = store;
    if (!store) return;
    connect(store, &Automation::AutomationStore::keptValueChanged, this, [this](const QString &name, const QString &) {
        if (name == m_variableName) refreshFromVariable();
    });
    connect(store, &Automation::AutomationStore::changed, this, &SelectTile::refreshFromVariable);
    refreshFromVariable();
}

QString SelectTile::variableValue(const Option &option) const
{
    return m_variableSource == QLatin1String("value") ? QString::number(option.value) : option.text;
}

void SelectTile::refreshFromVariable()
{
    // 跟着通道走时以设备回报为准；下拉列表正开着时先不动
    if (!m_automation || m_variableName.isEmpty() || m_feedbackChannel >= 0 || m_box->view()->isVisible())
        return;
    if (!m_automation->variables().contains(m_variableName))
        return;
    const QString current = m_automation->variables().value(m_variableName);
    for (int i = 0; i < m_options.size(); ++i) {
        if (variableValue(m_options.at(i)) == current) {
            if (i != m_current) show(i);
            return;
        }
    }
}

void SelectTile::activated(int index)
{
    if (index < 0 || index >= m_options.size())
        return;
    const Option &option = m_options.at(index);
    if (!option.command.isEmpty())
        emit commandRequested(option.command.toUtf8() + m_lineEnding);
    // 绑定了变量：写进去(绑定了就是共享的，流程读得到)
    if (m_automation && !m_variableName.isEmpty() && m_automation->share(m_variableName))
        m_automation->setSharedValue(m_variableName, variableValue(option));
    // 跟着通道走：只发命令，显示的还是设备回报的那一项，等它回报了才变
    if (m_feedbackChannel >= 0)
        show(m_current);
    else
        show(index);
}

void SelectTile::refreshFromChannel()
{
    if (m_feedbackChannel < 0 || m_feedbackChannel >= m_store->count() || m_box->view()->isVisible())
        return;  // 下拉列表正开着：先不动它，免得用户正要点的那一项跳走
    const ChannelStore::Channel &channel = m_store->channel(m_feedbackChannel);
    if (channel.samples.isEmpty())
        return;
    const float value = channel.samples.last();
    if (!std::isfinite(value))
        return;
    const qint64 rounded = std::llround(double(value));
    int index = -1;
    for (int i = 0; i < m_options.size(); ++i) {
        if (m_options.at(i).value == rounded) {
            index = i;
            break;
        }
    }
    if (index != m_current)
        show(index);  // 表里没有这个数值：哪一项都不选，显示「请选择」
}

bool SelectTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_box) {
        // 滚轮在下拉框上会直接换项：鼠标路过滚一下就给设备发了命令，不让它换
        if (event->type() == QEvent::Wheel) {
            event->ignore();
            return true;
        }
        if (event->type() == QEvent::MouseButtonPress && m_options.isEmpty()) {
            openSettings();
            return true;
        }
    }
    return Tile::eventFilter(watched, event);
}

void SelectTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("模式选择设置"));

    auto *text = new QLineEdit(m_text, &dialog);
    text->setPlaceholderText(tr("下拉框旁显示的文字，例如 控制模式"));

    // 选项表：每行 数值、文字、命令，右边 ✕ 删掉这一行。行多了可以滚动(写法跟枚举显示控件的对照表一样)
    struct Row
    {
        QWidget *widget;
        QSpinBox *value;
        QLineEdit *text;
        QLineEdit *command;
    };
    QList<Row> rows;
    auto *rowsWidget = new QWidget;
    auto *rowsLayout = new QVBoxLayout(rowsWidget);
    rowsLayout->setContentsMargins(0, 0, 0, 0);
    rowsLayout->setSpacing(6);
    rowsLayout->addStretch();

    auto *scroll = new QScrollArea(&dialog);
    scroll->setWidget(rowsWidget);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumHeight(160);

    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hintError");
    error->hide();

    auto addRow = [&](const Option &option) {
        auto *widget = new QWidget(rowsWidget);
        auto *value = new QSpinBox(widget);
        value->setRange(-1000000000, 1000000000);
        value->setValue(int(qBound(qint64(-1000000000), option.value, qint64(1000000000))));
        value->setMinimumWidth(80);
        value->setToolTip(tr("跟着通道走时，通道的值等于它就显示这一项"));
        auto *label = new QLineEdit(option.text, widget);
        label->setPlaceholderText(tr("显示的文字"));
        auto *command = new QLineEdit(option.command, widget);
        command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        command->setPlaceholderText(tr("发送的命令，例如 MODE 1"));
        auto *remove = new QToolButton(widget);
        remove->setObjectName(QStringLiteral("closeButton"));
        Theme::setButtonIcon(remove, QStringLiteral("close"), QStringLiteral("iconText"), 11);
        remove->setToolTip(tr("删掉这一行"));

        auto *layout = new QHBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(value);
        layout->addWidget(label, 1);
        layout->addWidget(command, 1);
        layout->addWidget(remove);
        rowsLayout->insertWidget(rowsLayout->count() - 1, widget);
        rows.append({widget, value, label, command});

        connect(remove, &QToolButton::clicked, &dialog, [&rows, widget] {
            for (int i = 0; i < rows.size(); ++i) {
                if (rows[i].widget == widget) {
                    rows.removeAt(i);
                    break;
                }
            }
            widget->deleteLater();  // 等这次点击处理完再删，不能在按钮自己的信号里马上删掉它
        });
    };
    for (const Option &option : m_options)
        addRow(option);

    auto *add = new QPushButton(tr("＋ 添加项"), &dialog);
    add->setProperty("size", "small");
    connect(add, &QPushButton::clicked, &dialog, [&] {
        qint64 next = 0;
        for (const Row &row : rows)
            next = qMax<qint64>(next, row.value->value() + 1);
        addRow({next, QString(), QString()});
        rows.last().text->setFocus();
    });

    auto *header = new QLabel(tr("每一项：数值、显示的文字、选中时发送的命令(命令可以空着，只切换不发)"), &dialog);
    header->setProperty("role", "note");
    header->setWordWrap(true);
    HelpText::attach(header);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto *feedback = new QComboBox(&dialog);
    feedback->addItem(tr("不绑定(选择后保持选中项)"), -1);
    const int count = qMax(m_store->count(), m_feedbackChannel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        feedback->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    feedback->setCurrentIndex(feedback->findData(m_feedbackChannel));
    feedback->setToolTip(tr("设备把当前模式当一路通道发回来时选它：显示数值对得上的那一项，\n选了只发命令，等设备回报了才变"));

    auto *variable = new QComboBox(&dialog);
    variable->setObjectName(QStringLiteral("selectVariable"));
    variable->addItem(tr("不绑定变量"), QString());
    if (m_automation)
        for (auto it = m_automation->variables().cbegin(); it != m_automation->variables().cend(); ++it)
            variable->addItem(it.key(), it.key());
    if (!m_variableName.isEmpty() && variable->findData(m_variableName) < 0)
        variable->addItem(tr("原变量已删除：%1").arg(m_variableName), m_variableName);
    variable->setCurrentIndex(qMax(0, variable->findData(m_variableName)));
    variable->setToolTip(tr("选中时把这一项写进变量，流程中用 ${变量名} 读取；流程修改变量后，下拉框显示对应的项"));
    auto *variableSource = new QComboBox(&dialog);
    variableSource->setObjectName(QStringLiteral("selectVariableSource"));
    variableSource->addItem(tr("选项文字"), QStringLiteral("text"));
    variableSource->addItem(tr("选项数值"), QStringLiteral("value"));
    variableSource->setCurrentIndex(qMax(0, variableSource->findData(m_variableSource)));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        // 同一个数值写了两行：跟着通道走时不知道该显示哪个
        QSet<int> seen;
        for (const Row &row : rows) {
            if (seen.contains(row.value->value())) {
                error->setText(tr("数值 %1 写了不止一行").arg(row.value->value()));
                error->show();
                return;
            }
            seen.insert(row.value->value());
        }
        dialog.accept();
    });

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("文字"), text);
    form->addRow(header);
    form->addRow(scroll);
    form->addRow(add);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("状态绑定通道"), feedback);
    form->addRow(tr("绑定变量"), variable);
    form->addRow(tr("写入变量的值"), variableSource);
    auto refreshVariableRow = [&] { form->setRowVisible(variableSource, !variable->currentData().toString().isEmpty()); };
    connect(variable, &QComboBox::currentIndexChanged, &dialog, refreshVariableRow);
    refreshVariableRow();
    form->addRow(error);
    form->addRow(buttons);
    dialog.resize(520, dialog.sizeHint().height());

    if (dialog.exec() != QDialog::Accepted)
        return;

    // 现在选着的那一项按数值记住，表改了以后还选它(删了就变成没选)
    const bool hadCurrent = m_current >= 0;
    const qint64 currentValue = hadCurrent ? m_options.at(m_current).value : 0;
    m_text = text->text().trimmed();
    m_options.clear();
    for (const Row &row : rows)
        m_options.append({row.value->value(), row.text->text().trimmed(), row.command->text().trimmed()});
    m_lineEnding = ending->currentData().toByteArray();
    m_feedbackChannel = feedback->currentData().toInt();
    m_variableName = variable->currentData().toString();
    m_variableSource = variableSource->currentData().toString();
    if (m_automation && !m_variableName.isEmpty())
        m_automation->share(m_variableName);  // 绑定了就是共享的：选的值流程读得到，流程改的下拉框跟着变
    m_current = -1;
    for (int i = 0; hadCurrent && i < m_options.size(); ++i) {
        if (m_options.at(i).value == currentValue)
            m_current = i;
    }
    rebuild();
    refreshFromChannel();
    refreshFromVariable();
}

// 保存：{"text": "控制模式", "options": [{"value": 0, "text": "停机", "command": "MODE 0"}, ...],
//        "lineEnding": "\r\n", "feedbackChannel": -1, "current": 1, "variable": "START_MODE", "variableSource": "text"}
// variable：绑定的变量(空 = 不绑定)；variableSource：写进变量的是选项的 text(文字)还是 value(数值)
// current：现在显示第几项(-1 = 没选)。重启后还显示它，但不重新发命令
QJsonObject SelectTile::saveSettings() const
{
    QJsonArray options;
    for (const Option &option : m_options)
        options.append(QJsonObject{{"value", option.value}, {"text", option.text}, {"command", option.command}});
    return {
        {"text", m_text},
        {"options", options},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"feedbackChannel", m_feedbackChannel},
        {"current", m_current},
        {"variable", m_variableName},
        {"variableSource", m_variableSource},
    };
}

void SelectTile::loadSettings(const QJsonObject &settings)
{
    m_text = settings.value("text").toString(m_text);
    m_options.clear();
    const QJsonArray options = settings.value("options").toArray();
    for (const QJsonValue &value : options) {
        const QJsonObject object = value.toObject();
        m_options.append({object.value("value").toInteger(), object.value("text").toString(),
                          object.value("command").toString()});
    }
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_feedbackChannel = qMax(-1, settings.value("feedbackChannel").toInt(-1));
    m_current = settings.value("current").toInt(-1);
    m_variableName = settings.value("variable").toString();
    m_variableSource = settings.value("variableSource").toString() == QLatin1String("value") ? QStringLiteral("value")
                                                                                             : QStringLiteral("text");
    rebuild();
    refreshFromChannel();
    refreshFromVariable();
}

// 删了 / 插了一个 function 通道：跟着的通道编号跟着挪；跟着的正好是被删的那个，就改成不跟(-1)
void SelectTile::channelRemoved(int index)
{
    if (m_feedbackChannel >= 0)
        m_feedbackChannel = afterRemoval(m_feedbackChannel, index, -1);
}

void SelectTile::channelInserted(int index)
{
    if (m_feedbackChannel >= 0)
        m_feedbackChannel = afterInsertion(m_feedbackChannel, index);
}

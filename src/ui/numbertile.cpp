#include "ui/numbertile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <cmath>

#include "automation/automationstore.h"
#include "data/commandstore.h"
#include "data/hexvalue.h"

NumberTile::NumberTile(const QString &title, Automation::AutomationStore *store, CommandStore *commands,
                       QWidget *parent)
    : Tile(title, parent), m_store(store), m_commands(commands), m_box(new QDoubleSpinBox(this))
{
    m_box->setKeyboardTracking(false);
    m_box->setFocusPolicy(Qt::StrongFocus);
    m_box->installEventFilter(this);
    m_box->setAlignment(Qt::AlignRight);
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 18, 8, 4);
    layout->addWidget(m_box);
    enableSettings();
    setContent(content);
    connect(m_box, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (m_store && !m_variable.isEmpty())
            m_store->setSharedValue(m_variable, QString::number(value, 'f', m_decimals));
        if (!m_commands || m_commandId.isEmpty()) return;
        const int index = m_commands->indexOf(m_commandId);
        if (index < 0) return;
        // 文本指令把 ${value} 换成数字；十六进制指令按 ${value:i16le} 这种编成字节
        Command command = m_commands->at(index);
        if (!command.hasPlaceholder(QStringLiteral("value"))) return;
        const QString text = QString::number(value, 'f', m_decimals);
        bool ok = command.fill(QStringLiteral("value"), text.toDouble(), text);
        const QByteArray payload = ok ? command.payload(&ok) : QByteArray();
        if (ok) emit commandRequested(payload);
    });
    if (store) {
        connect(store, &Automation::AutomationStore::keptValueChanged, this,
                [this](const QString &name, const QString &) { if (name == m_variable) refresh(); });
        connect(store, &Automation::AutomationStore::changed, this, &NumberTile::refresh);
    }
    refresh();
}

bool NumberTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_box && event->type() == QEvent::Wheel && !m_box->hasFocus()) {
        event->ignore();
        return true;
    }
    return Tile::eventFilter(watched, event);
}

void NumberTile::refresh()
{
    // 改范围 / 小数位数时数值框会把值夹进范围、四舍五入，并发 valueChanged：
    // 那不是用户在改，不能拿去改变量、给设备发命令(读布局时就会这样)
    const QSignalBlocker block(m_box);
    m_box->setRange(m_minimum, m_maximum);
    m_box->setDecimals(m_decimals);
    m_box->setSuffix(m_unit.isEmpty() ? QString() : QStringLiteral(" ") + m_unit);
    const bool available = m_store && m_store->isKept(m_variable) && !m_variable.isEmpty();
    m_box->setEnabled(available);
    if (!available) {
        m_box->setToolTip(tr("在设置里绑定自动化里开了「保留值」的变量"));
        return;
    }
    bool ok = false;
    const double value = m_store->variables().value(m_variable).toDouble(&ok);
    m_box->setToolTip(ok ? tr("修改共享变量「%1」").arg(m_variable) : tr("变量「%1」不是数值").arg(m_variable));
    if (ok && std::isfinite(value))
        m_box->setValue(value);
}

void NumberTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("数值输入设置"));
    auto *form = new QFormLayout(&dialog);
    auto *variable = new QComboBox(&dialog);
    variable->addItem(tr("请选择保留值的变量"), QString());
    if (m_store) {
        for (auto it = m_store->variables().cbegin(); it != m_store->variables().cend(); ++it)
            if (m_store->isKept(it.key()) && m_store->variableFileBy(it.key()) == FileStore::Match::Any)
                variable->addItem(it.key(), it.key());
    }
    if (!m_variable.isEmpty() && variable->findData(m_variable) < 0)
        variable->addItem(tr("原变量已删除：%1").arg(m_variable), m_variable);
    variable->setCurrentIndex(qMax(0, variable->findData(m_variable)));
    auto *command = new QComboBox(&dialog);
    command->addItem(tr("只修改变量，不发送"), QString());
    if (m_commands) {
        for (int i = 0; i < m_commands->count(); ++i) {
            const Command &item = m_commands->at(i);
            // 能填值的指令：文本里有 ${value}，或者十六进制里有写对了的 ${value:类型}
            if (item.hasPlaceholder(QStringLiteral("value"))
                && (item.format == Command::Format::Text || HexValue::check(item.content)))
                command->addItem(item.name, item.id);
        }
    }
    if (!m_commandId.isEmpty() && command->findData(m_commandId) < 0)
        command->addItem(tr("原指令已删除或缺少 ${value}"), m_commandId);
    command->setCurrentIndex(qMax(0, command->findData(m_commandId)));
    auto number = [&dialog](double value) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setRange(-1e12, 1e12);
        box->setDecimals(6);
        box->setValue(value);
        return box;
    };
    auto *minimum = number(m_minimum);
    auto *maximum = number(m_maximum);
    auto *decimals = new QComboBox(&dialog);
    for (int i = 0; i <= 6; ++i) decimals->addItem(QString::number(i), i);
    decimals->setCurrentIndex(m_decimals);
    auto *unit = new QLineEdit(m_unit, &dialog);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(tr("共享变量"), variable);
    form->addRow(tr("修改时发送"), command);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(tr("单位"), unit);
    form->addRow(buttons);
    auto validate = [=] {
        const QString name = variable->currentData().toString();
        buttons->button(QDialogButtonBox::Save)->setEnabled(
            minimum->value() < maximum->value() && m_store && m_store->isKept(name)
            && m_store->variableFileBy(name) == FileStore::Match::Any
            && (command->currentData().toString().isEmpty()
                || (m_commands && m_commands->indexOf(command->currentData().toString()) >= 0)));
    };
    connect(variable, &QComboBox::currentIndexChanged, &dialog, validate);
    connect(minimum, &QDoubleSpinBox::valueChanged, &dialog, validate);
    connect(maximum, &QDoubleSpinBox::valueChanged, &dialog, validate);
    connect(command, &QComboBox::currentIndexChanged, &dialog, validate);
    validate();
    if (dialog.exec() != QDialog::Accepted) return;
    m_variable = variable->currentData().toString();
    m_commandId = command->currentData().toString();
    m_minimum = minimum->value();
    m_maximum = maximum->value();
    m_decimals = decimals->currentData().toInt();
    m_unit = unit->text().trimmed();
    refresh();
}

QJsonObject NumberTile::saveSettings() const
{
    return {{"variable", m_variable}, {"commandId", m_commandId}, {"min", m_minimum}, {"max", m_maximum},
            {"decimals", m_decimals}, {"unit", m_unit}};
}

void NumberTile::loadSettings(const QJsonObject &settings)
{
    m_variable = settings.value("variable").toString();
    m_commandId = settings.value("commandId").toString();
    m_minimum = settings.value("min").toDouble(-1000000);
    m_maximum = settings.value("max").toDouble(1000000);
    if (m_maximum <= m_minimum) m_maximum = m_minimum + 1;
    m_decimals = qBound(0, settings.value("decimals").toInt(2), 6);
    m_unit = settings.value("unit").toString();
    refresh();
}

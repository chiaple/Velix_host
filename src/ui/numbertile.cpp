#include "ui/numbertile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QJsonObject>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>

#include <cmath>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "data/commandstore.h"
#include "data/hexvalue.h"

NumberTile::NumberTile(const QString &title, Automation::AutomationStore *store, CommandStore *commands,
                       QWidget *parent)
    : Tile(title, parent), m_store(store), m_commands(commands), m_box(new QDoubleSpinBox(this)),
      m_edit(new QLineEdit(this))
{
    m_box->setKeyboardTracking(false);
    m_box->setFocusPolicy(Qt::StrongFocus);
    m_box->installEventFilter(this);
    m_box->setAlignment(Qt::AlignRight);
    m_edit->hide();
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 18, 8, 4);
    layout->addWidget(m_box);
    layout->addWidget(m_edit);
    enableSettings();
    setContent(content);
    connect(m_box, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        const QString text = QString::number(value, 'f', m_decimals);
        if (m_store && !m_variable.isEmpty())
            m_store->setSharedValue(m_variable, text);
        sendValue(text.toDouble(), text);
    });
    // 文字：按回车或离开输入框才算改完(打一个字就改一次变量、发一次指令不合适)
    connect(m_edit, &QLineEdit::editingFinished, this, [this] {
        const QString text = m_edit->text().trimmed();
        if (!m_store || m_variable.isEmpty() || m_store->variables().value(m_variable) == text)
            return;
        m_store->setSharedValue(m_variable, text);
        sendValue(text.toDouble(), text);
    });
    if (store) {
        connect(store, &Automation::AutomationStore::keptValueChanged, this,
                [this](const QString &name, const QString &) { if (name == m_variable) refresh(); });
        connect(store, &Automation::AutomationStore::changed, this, &NumberTile::refresh);
    }
    refresh();
}

void NumberTile::sendValue(double value, const QString &text)
{
    if (!m_commands || m_commandId.isEmpty()) return;
    const int index = m_commands->indexOf(m_commandId);
    if (index < 0) return;
    // 文本指令把 ${value} 换成输入的内容；十六进制指令按 ${value:i16le} 这种把数字编成字节
    Command command = m_commands->at(index);
    if (!command.hasPlaceholder(QStringLiteral("value"))) return;
    if (isText() && command.format != Command::Format::Text) return;
    bool ok = command.fill(QStringLiteral("value"), value, text);
    const QByteArray payload = ok ? command.payload(&ok) : QByteArray();
    if (ok) emit commandRequested(payload);
}

bool NumberTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_box && event->type() == QEvent::Wheel && !m_box->hasFocus()) {
        event->ignore();
        return true;
    }
    return Tile::eventFilter(watched, event);
}

// 名称标签显示绑定的变量名；用户自己改过名字(不是默认的「输入框 N」)就显示用户起的名字
QString NumberTile::titleText() const
{
    const QRegularExpression defaultName(QStringLiteral("^%1 \\d+$").arg(QRegularExpression::escape(tr("输入框"))));
    if (!m_variable.isEmpty() && defaultName.match(title()).hasMatch())
        return m_variable.toHtmlEscaped();
    return Tile::titleText();
}

void NumberTile::setProfileStore(const Automation::ProfileStore *profiles)
{
    m_profiles = profiles;
    if (profiles)  // 换方案、方案改名
        connect(profiles, &Automation::ProfileStore::changed, this, &NumberTile::refresh);
    refresh();
}

// 改不了的原因：没绑定、变量在别的方案里、变量删了
QString NumberTile::unavailableReason(QString *tip) const
{
    if (m_variable.isEmpty() || !m_store) {
        *tip = tr("右键「设置…」绑定自动化里的一个变量");
        return tr("未绑定变量");
    }
    if (!m_store->variables().contains(m_variable) && m_profiles) {
        QStringList owners;
        for (int i = 0; i < m_profiles->count(); ++i) {
            if (i == m_profiles->currentIndex()) continue;
            const Automation::ProfileStore::Profile &profile = m_profiles->at(i);
            if (profile.automation.value(QStringLiteral("variables")).toObject().contains(m_variable))
                owners.append(profile.name);
        }
        if (!owners.isEmpty()) {
            *tip = tr("变量「%1」属于自动化方案「%2」，切换到该方案后可修改").arg(m_variable, owners.join(QStringLiteral("、")));
            return tr("属于方案「%1」").arg(owners.join(QStringLiteral("、")));
        }
    }
    if (!m_store->variables().contains(m_variable)) {
        *tip = tr("当前自动化方案里没有变量「%1」，右键「设置…」重新绑定").arg(m_variable);
        return tr("变量不存在");
    }
    *tip = tr("右键「设置…」重新绑定变量「%1」").arg(m_variable);
    return tr("变量未共享");
}

void NumberTile::refresh()
{
    refreshTitle();
    m_box->setVisible(!isText());
    m_edit->setVisible(isText());
    // 改范围 / 小数位数时数值框会把值夹进范围、四舍五入，并发 valueChanged：
    // 那不是用户在改，不能拿去改变量、给设备发命令(读布局时就会这样)
    const QSignalBlocker block(m_box);
    m_box->setRange(m_minimum, m_maximum);
    m_box->setDecimals(m_decimals);
    m_box->setSuffix(m_unit.isEmpty() ? QString() : QStringLiteral(" ") + m_unit);
    const bool available = m_store && m_store->isKept(m_variable) && !m_variable.isEmpty();
    m_box->setEnabled(available);
    m_edit->setEnabled(available);
    if (!available) {
        QString tip;
        const QString reason = unavailableReason(&tip);
        m_box->setToolTip(tip);
        m_edit->setToolTip(tip);
        const QSignalBlocker editBlock(m_edit);
        m_edit->clear();  // 留着别的方案的旧值会让人以为还能改
        m_edit->setPlaceholderText(reason);
        return;
    }
    const QString current = m_store->variables().value(m_variable);
    if (isText()) {
        m_edit->setPlaceholderText(tr("输入后按回车"));
        m_edit->setToolTip(tr("修改共享变量「%1」，按回车或离开输入框生效").arg(m_variable));
        if (!m_edit->hasFocus() || m_edit->text().trimmed() == current) {  // 正在打字时不打断
            const QSignalBlocker editBlock(m_edit);
            m_edit->setText(current);
        }
        return;
    }
    bool ok = false;
    const double value = current.toDouble(&ok);
    m_box->setToolTip(ok ? tr("修改共享变量「%1」").arg(m_variable) : tr("变量「%1」不是数值").arg(m_variable));
    if (ok && std::isfinite(value))
        m_box->setValue(value);
}

void NumberTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("输入框设置"));
    auto *form = new QFormLayout(&dialog);
    auto *mode = new QComboBox(&dialog);
    mode->addItem(tr("数字"), QStringLiteral("number"));
    mode->addItem(tr("文字"), QStringLiteral("text"));
    mode->setCurrentIndex(qMax(0, mode->findData(m_mode)));
    auto *variable = new QComboBox(&dialog);
    variable->addItem(tr("请选择变量"), QString());
    if (m_store) {
        for (auto it = m_store->variables().cbegin(); it != m_store->variables().cend(); ++it)
            variable->addItem(it.key(), it.key());
    }
    if (!m_variable.isEmpty() && variable->findData(m_variable) < 0)
        variable->addItem(tr("原变量已删除：%1").arg(m_variable), m_variable);
    variable->setCurrentIndex(qMax(0, variable->findData(m_variable)));
    auto *command = new QComboBox(&dialog);
    // 能填值的指令：文本里有 ${value}，或者十六进制里有写对了的 ${value:类型}(只有数字能编成字节)
    auto fillCommands = [=] {
        const QString selected = command->currentData().isValid() ? command->currentData().toString() : m_commandId;
        const bool text = mode->currentData().toString() == QLatin1String("text");
        command->clear();
        command->addItem(tr("只修改变量，不发送"), QString());
        if (m_commands) {
            for (int i = 0; i < m_commands->count(); ++i) {
                const Command &item = m_commands->at(i);
                if (item.hasPlaceholder(QStringLiteral("value"))
                    && (item.format == Command::Format::Text || (!text && HexValue::check(item.content))))
                    command->addItem(item.name, item.id);
            }
        }
        if (!selected.isEmpty() && command->findData(selected) < 0)
            command->addItem(tr("原指令已删除或缺少 ${value}"), selected);
        command->setCurrentIndex(qMax(0, command->findData(selected)));
    };
    fillCommands();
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
    form->addRow(tr("输入类型"), mode);
    form->addRow(tr("共享变量"), variable);
    form->addRow(tr("修改时发送"), command);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(tr("单位"), unit);
    form->addRow(buttons);
    // 文字没有范围、小数位数、单位
    auto updateRows = [=, &dialog] {
        const bool number = mode->currentData().toString() != QLatin1String("text");
        for (QWidget *field : {static_cast<QWidget *>(minimum), static_cast<QWidget *>(maximum),
                               static_cast<QWidget *>(decimals), static_cast<QWidget *>(unit)})
            form->setRowVisible(field, number);
        dialog.adjustSize();
    };
    auto validate = [=] {
        const QString name = variable->currentData().toString();
        const bool number = mode->currentData().toString() != QLatin1String("text");
        buttons->button(QDialogButtonBox::Save)->setEnabled(
            (!number || minimum->value() < maximum->value()) && m_store && m_store->variables().contains(name)
            && (command->currentData().toString().isEmpty()
                || (m_commands && m_commands->indexOf(command->currentData().toString()) >= 0)));
    };
    connect(variable, &QComboBox::currentIndexChanged, &dialog, validate);
    connect(minimum, &QDoubleSpinBox::valueChanged, &dialog, validate);
    connect(maximum, &QDoubleSpinBox::valueChanged, &dialog, validate);
    connect(command, &QComboBox::currentIndexChanged, &dialog, validate);
    connect(mode, &QComboBox::currentIndexChanged, &dialog, [=] { fillCommands(); updateRows(); validate(); });
    updateRows();
    validate();
    if (dialog.exec() != QDialog::Accepted) return;
    m_mode = mode->currentData().toString();
    m_variable = variable->currentData().toString();
    if (m_store && !m_variable.isEmpty())
        m_store->share(m_variable);  // 绑定了就是共享的
    m_commandId = command->currentData().toString();
    m_minimum = minimum->value();
    m_maximum = maximum->value();
    m_decimals = decimals->currentData().toInt();
    m_unit = unit->text().trimmed();
    refresh();
}

QJsonObject NumberTile::saveSettings() const
{
    return {{"mode", m_mode}, {"variable", m_variable}, {"commandId", m_commandId}, {"min", m_minimum}, {"max", m_maximum},
            {"decimals", m_decimals}, {"unit", m_unit}};
}

void NumberTile::loadSettings(const QJsonObject &settings)
{
    m_mode = settings.value("mode").toString() == QLatin1String("text") ? QStringLiteral("text") : QStringLiteral("number");
    m_variable = settings.value("variable").toString();
    m_commandId = settings.value("commandId").toString();
    m_minimum = settings.value("min").toDouble(-1000000);
    m_maximum = settings.value("max").toDouble(1000000);
    if (m_maximum <= m_minimum) m_maximum = m_minimum + 1;
    m_decimals = qBound(0, settings.value("decimals").toInt(2), 6);
    m_unit = settings.value("unit").toString();
    refresh();
}

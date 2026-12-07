#include "ui/numbertile.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QFormLayout>
#include <QJsonObject>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QStyle>

#include <cmath>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/hexvalue.h"

namespace {
class TooltipStringListModel : public QStringListModel
{
public:
    using QStringListModel::QStringListModel;

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override
    {
        if (role == Qt::ToolTipRole)
            return QStringListModel::data(index, Qt::DisplayRole);
        return QStringListModel::data(index, role);
    }
};
}  // namespace

NumberTile::NumberTile(const QString &title, Automation::AutomationStore *store, CommandStore *commands,
                       QWidget *parent)
    : Tile(title, parent), m_store(store), m_commands(commands), m_edit(new QLineEdit(this))
{
    m_edit->installEventFilter(this);
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 18, 8, 4);
    layout->addWidget(m_edit);
    enableSettings();
    setContent(content);
    // 按回车或离开输入框才算改完(打一个字就改一次变量、发一次指令不合适)
    connect(m_edit, &QLineEdit::editingFinished, this, [this] { commit(m_edit->text().trimmed()); });
    if (store) {
        connect(store, &Automation::AutomationStore::keptValueChanged, this,
                [this](const QString &name, const QString &) { if (name == m_variable) refresh(); });
        connect(store, &Automation::AutomationStore::changed, this, [this] {
            refreshCompleter();
            refresh();
        });
    }
    refreshCompleter();
    refresh();
}

void NumberTile::commit(const QString &text)
{
    if (!m_store || m_variable.isEmpty() || !m_store->isKept(m_variable)
        || m_store->variables().value(m_variable) == text)
        return;
    m_store->setSharedValue(m_variable, text);
    sendValue(text);
}

void NumberTile::sendValue(const QString &text)
{
    if (!m_commands || m_commandId.isEmpty()) return;
    const int index = m_commands->indexOf(m_commandId);
    if (index < 0) return;
    // 文本指令把 ${value} 换成输入的内容；十六进制指令按 ${value:i16le} 这种把数字编成字节(不是数字就不发)
    Command command = m_commands->at(index);
    if (!command.hasPlaceholder(QStringLiteral("value"))) return;
    bool number = false;
    const double value = text.toDouble(&number);
    if (command.format != Command::Format::Text && !number) return;
    bool ok = command.fill(QStringLiteral("value"), value, text);
    const QByteArray payload = ok ? command.payload(&ok) : QByteArray();
    if (ok) emit commandRequested(payload);
}

// 框里是数字时：↑ / ↓、滚轮(输入框有焦点时)按最后一位加减，小数位数不变(0.5 → 0.6，800 → 801)，马上生效
bool NumberTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_edit && m_edit->isEnabled()
        && (event->type() == QEvent::KeyPress || (event->type() == QEvent::Wheel && m_edit->hasFocus()))) {
        // 联想下拉正展开时，↑ / ↓ 留给下拉列表选候选项
        if (event->type() == QEvent::KeyPress) {
            if (QCompleter *c = m_edit->completer(); c && c->popup() && c->popup()->isVisible())
                return Tile::eventFilter(watched, event);
        }
        int direction = 0;
        if (event->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(event)->key();
            direction = key == Qt::Key_Up ? 1 : key == Qt::Key_Down ? -1 : 0;
        } else {
            const int delta = static_cast<QWheelEvent *>(event)->angleDelta().y();
            direction = delta > 0 ? 1 : delta < 0 ? -1 : 0;
        }
        const QString text = m_edit->text().trimmed();
        bool ok = false;
        const double value = text.toDouble(&ok);
        if (direction != 0 && ok && std::isfinite(value)) {
            const int dot = text.indexOf(QLatin1Char('.'));
            const int decimals = dot < 0 ? 0 : int(text.size() - dot - 1);
            if (!text.contains(QLatin1Char('e'), Qt::CaseInsensitive) && decimals <= 9) {
                const QString next = QString::number(value + direction * std::pow(10.0, -decimals), 'f', decimals);
                m_edit->setText(next);
                commit(next);
                return true;
            }
        }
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

void NumberTile::setFileStore(const FileStore *files)
{
    m_files = files;
    if (files)
        connect(files, &FileStore::changed, this, &NumberTile::refreshCompleter);
    refreshCompleter();
}

void NumberTile::refreshCompleter()
{
    QStringList candidates;
    if (m_store && !m_variable.isEmpty()) {
        for (const QString &choice : m_store->variableInput(m_variable).choices) {
            if (!choice.isEmpty() && !candidates.contains(choice))
                candidates.append(choice);
        }
    }
    if (m_files && m_files->count() > 0) {
        for (const QString &tag : m_files->allTags()) {
            if (!tag.isEmpty() && !candidates.contains(tag))
                candidates.append(tag);
        }
        for (int i = 0; i < m_files->count(); ++i) {
            const QString &name = m_files->at(i).name;
            if (!name.isEmpty() && !candidates.contains(name))
                candidates.append(name);
        }
    }
    if (candidates.isEmpty()) {
        m_edit->setCompleter(nullptr);
        return;
    }
    auto *completer = new QCompleter(m_edit);
    completer->setModel(new TooltipStringListModel(candidates, completer));
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    if (QAbstractItemView *popup = completer->popup())
        popup->setTextElideMode(Qt::ElideMiddle);
    auto updatePopupWidth = [edit = m_edit, completer] {
        QAbstractItemView *popup = completer->popup();
        QAbstractItemModel *model = completer->completionModel();
        if (!popup || !model)
            return;
        const QFontMetrics fm(popup->font());
        int maxW = 0;
        const int rows = qMin(model->rowCount(), 50);
        for (int r = 0; r < rows; ++r)
            maxW = qMax(maxW, fm.horizontalAdvance(model->index(r, 0).data(Qt::DisplayRole).toString()));
        const int scrollW = popup->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, popup);
        const int width = qMax(edit->width(), qMin(maxW + scrollW + 28, 480));
        popup->setMinimumWidth(width);
        if (popup->isVisible() && popup->width() != width) {
            popup->resize(width, popup->height());
            if (QScreen *screen = popup->screen()) {
                const QRect avail = screen->availableGeometry();
                if (popup->geometry().right() > avail.right())
                    popup->move(qMax(avail.left(), avail.right() - width + 1), popup->y());
            }
        }
    };
    if (QAbstractItemModel *cm = completer->completionModel()) {
        connect(cm, &QAbstractItemModel::modelReset, completer, updatePopupWidth);
        connect(cm, &QAbstractItemModel::rowsInserted, completer, updatePopupWidth);
        connect(cm, &QAbstractItemModel::rowsRemoved, completer, updatePopupWidth);
        connect(cm, &QAbstractItemModel::layoutChanged, completer, updatePopupWidth);
    }
    updatePopupWidth();
    connect(completer, qOverload<const QString &>(&QCompleter::activated), this,
            [this](const QString &text) { commit(text.trimmed()); });
    m_edit->setCompleter(completer);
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
    const bool available = m_store && m_store->isKept(m_variable) && !m_variable.isEmpty();
    m_edit->setEnabled(available);
    if (!available) {
        QString tip;
        const QString reason = unavailableReason(&tip);
        m_edit->setToolTip(tip);
        const QSignalBlocker editBlock(m_edit);
        m_edit->clear();  // 留着别的方案的旧值会让人以为还能改
        m_edit->setPlaceholderText(reason);
        return;
    }
    const QString current = m_store->variables().value(m_variable);
    m_edit->setPlaceholderText(tr("输入后按回车"));
    m_edit->setToolTip(tr("修改共享变量「%1」，按回车或离开输入框生效；是数字时可按 ↑ / ↓ 微调").arg(m_variable));
    if (!m_edit->hasFocus() || m_edit->text().trimmed() == current) {  // 正在打字时不打断
        const QSignalBlocker editBlock(m_edit);
        m_edit->setText(current);
    }
}

void NumberTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("输入框设置"));
    auto *form = new QFormLayout(&dialog);
    auto *variable = new QComboBox(&dialog);
    variable->addItem(tr("请选择变量"), QString());
    if (m_store) {
        for (auto it = m_store->variables().cbegin(); it != m_store->variables().cend(); ++it)
            variable->addItem(it.key(), it.key());
    }
    if (!m_variable.isEmpty() && variable->findData(m_variable) < 0)
        variable->addItem(tr("原变量已删除：%1").arg(m_variable), m_variable);
    variable->setCurrentIndex(qMax(0, variable->findData(m_variable)));
    // 能填值的指令：文本里有 ${value}，或者十六进制里有写对了的 ${value:类型}(输入的是数字才发)
    auto *command = new QComboBox(&dialog);
    command->addItem(tr("只修改变量，不发送"), QString());
    if (m_commands) {
        for (int i = 0; i < m_commands->count(); ++i) {
            const Command &item = m_commands->at(i);
            if (item.hasPlaceholder(QStringLiteral("value"))
                && (item.format == Command::Format::Text || HexValue::check(item.content)))
                command->addItem(item.name, item.id);
        }
    }
    if (!m_commandId.isEmpty() && command->findData(m_commandId) < 0)
        command->addItem(tr("原指令已删除或缺少 ${value}"), m_commandId);
    command->setCurrentIndex(qMax(0, command->findData(m_commandId)));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(tr("共享变量"), variable);
    form->addRow(tr("修改时发送"), command);
    form->addRow(buttons);
    auto validate = [=] {
        const QString name = variable->currentData().toString();
        buttons->button(QDialogButtonBox::Save)->setEnabled(
            m_store && m_store->variables().contains(name)
            && (command->currentData().toString().isEmpty()
                || (m_commands && m_commands->indexOf(command->currentData().toString()) >= 0)));
    };
    connect(variable, &QComboBox::currentIndexChanged, &dialog, validate);
    connect(command, &QComboBox::currentIndexChanged, &dialog, validate);
    validate();
    if (dialog.exec() != QDialog::Accepted) return;
    m_variable = variable->currentData().toString();
    if (m_store && !m_variable.isEmpty())
        m_store->share(m_variable);  // 绑定了就是共享的
    m_commandId = command->currentData().toString();
    refreshCompleter();
    refresh();
}

QJsonObject NumberTile::saveSettings() const
{
    return {{"variable", m_variable}, {"commandId", m_commandId}};
}

// 老布局里的 mode、min、max、decimals、unit 不再用(数字、文字合成了一个输入框)，读到也不管
void NumberTile::loadSettings(const QJsonObject &settings)
{
    m_variable = settings.value("variable").toString();
    m_commandId = settings.value("commandId").toString();
    refreshCompleter();
    refresh();
}

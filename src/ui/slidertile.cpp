#include "ui/slidertile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QBoxLayout>
#include <QTimer>
#include <QVariantAnimation>
#include <QToolButton>
#include <QToolTip>

#include <cmath>

#include "data/commandstore.h"
#include "ui/controlfeedback.h"
#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

const QString kPlaceholder = QStringLiteral("${value}");  // 命令里写它的地方换成滑条的值
constexpr double kMaxPositions = 1000000;                 // 最多分多少档：再细的话拖一个像素就跳好几百档，没意义
constexpr int kSendIntervalMs = 100;

// 从最小值到最大值一共多少档(最后一档不够一个步长也算一档，停在最大值上)
int positionCount(double minimum, double maximum, double step)
{
    return int(std::ceil((maximum - minimum) / step - 1e-9));
}

// 设置里填的数合不合理，不合理返回原因(空 = 没问题)。保存设置和读布局文件都用它
QString checkRange(double minimum, double maximum, double step, int decimals)
{
    if (maximum <= minimum)
        return QObject::tr("最大值要比最小值大");
    if (step <= 0)
        return QObject::tr("步长要大于 0");
    if ((maximum - minimum) / step > kMaxPositions)
        return QObject::tr("步长太小：从最小值到最大值最多分一百万档");
    // 步长比小数位数能表示的还细(比如步长 0.25、小数 1 位)：数值框显示不出来，发出去的值也不对。
    // 从 0 位开始试，找到能把步长写准的最少位数
    auto exact = [step](int places) {
        const double scaled = step * std::pow(10.0, places);
        return std::abs(scaled - std::round(scaled)) < 1e-6 * qMax(1.0, scaled);
    };
    if (!exact(decimals)) {
        for (int places = decimals + 1; places <= 6; ++places) {
            if (exact(places))
                return QObject::tr("步长 %1 要至少 %2 位小数").arg(step).arg(places);
        }
        return QObject::tr("步长最多 6 位小数");
    }
    return {};
}

// 设置里填数的输入框：最多 6 位小数，但不补零(显示 10 而不是 10.000000)。
// 继承 QDoubleSpinBox，只重写"数值 → 显示的文字"这一个虚函数，别的(输入、上下箭头)照旧
class NumberBox : public QDoubleSpinBox
{
public:
    using QDoubleSpinBox::QDoubleSpinBox;  // 构造函数直接用父类的

protected:
    QString textFromValue(double value) const override
    {
        return QString::number(value, 'g', 12);  // 'g'：去掉末尾的 0，12 位有效数字
    }
};

} // namespace

SliderTile::SliderTile(const QString &title, CommandStore *commands, QWidget *parent)
    : SliderTile(title, commands, new QSlider(Qt::Horizontal), false, parent)
{
}

QString SliderTile::settingsTitle() const
{
    return tr("滑条设置");
}

SliderTile::SliderTile(const QString &title, CommandStore *commands, QAbstractSlider *slider, bool stacked,
                       QWidget *parent)
    : Tile(title, parent)
    , m_row(nullptr)
    , m_slider(slider)
    , m_box(new QDoubleSpinBox(this))
    , m_sendTimer(new QTimer(this))
    , m_commands(commands)
{
    // 侧边栏里改了、删了指令：提示文字跟着变；下次值变了一定发(内容可能变了)
    if (m_commands) {
        connect(m_commands, &CommandStore::changed, this, [this] {
            m_lastSent.clear();
            refreshToolTip();
        });
    }

    // keyboardTracking 关掉：在框里打 "1500" 的过程中不会先后收到 1、15、150，回车或者离开输入框才算改完
    m_box->setKeyboardTracking(false);
    m_box->setMinimumWidth(72);
    m_box->setAlignment(Qt::AlignRight);

    m_sendTimer->setSingleShot(true);  // 只响一次，不是每 100 ms 一直响
    m_sendTimer->setInterval(kSendIntervalMs);
    connect(m_sendTimer, &QTimer::timeout, this, [this] { sendValue(); });

    m_slider->setParent(this);
    connect(m_slider, &QAbstractSlider::valueChanged, this, &SliderTile::sliderMoved);
    // 松手：马上把最后的值发出去(攒着没发的那条不用再等了)
    connect(m_slider, &QAbstractSlider::sliderPressed, this, [this] {
        // 过渡动画途中按住滑条：停在手下的位置，交给用户
        if (m_valueAnimation && m_valueAnimation->state() == QAbstractAnimation::Running) {
            stopValueAnimation();
            showValue(m_value);
        }
    });
    connect(m_slider, &QAbstractSlider::sliderReleased, this, [this] {
        m_sendTimer->stop();
        if (hasTarget() && m_sendOnRelease) sendValue(m_explicitTrigger);
        else if (hasTarget() && m_sendWhileDragging) sendValue();
    });
    connect(m_box, &QDoubleSpinBox::valueChanged, this, &SliderTile::valueEdited);

    // 滚轮：Qt 默认鼠标路过滑条、数值框时一滚就改值，在工作台上很容易误碰、把命令发给设备。
    // 改成先点一下(拿到焦点)才能用滚轮调。StrongFocus：点击和 Tab 键都能拿到焦点，滚轮不能
    for (QWidget *widget : {static_cast<QWidget *>(m_slider), static_cast<QWidget *>(m_box)}) {
        widget->setFocusPolicy(Qt::StrongFocus);
        widget->installEventFilter(this);
    }

    // 上面留出名字的位置(见 titleSizeChanged)，下面一行：滑条占满左边，数值框在右边
    auto *content = new QWidget(this);
    m_row = new QBoxLayout(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight, content);
    m_row->setSpacing(stacked ? 4 : 12);
    m_row->addWidget(m_slider, 1);
    m_row->addWidget(m_box, 0, stacked ? Qt::AlignHCenter : Qt::Alignment());

    enableSettings();
    setContent(content);
    titleSizeChanged(titleSize());  // 基类构造时调不到这个子类版本，这里补一次
    refreshToolTip();
    applyRange();
}

void SliderTile::setAutomationStore(Automation::AutomationStore *store, const Automation::ProfileStore *profiles)
{
    m_profiles = profiles;
    m_automation = store;
    if (!store) return;
    connect(store, &Automation::AutomationStore::keptValueChanged, this,
            [this](const QString &name, const QString &) {
        if (name == m_variableName) refreshShared();
    });
    connect(store, &Automation::AutomationStore::changed, this, [this] {
        clearMissingVariable();
        refreshShared();
    });
    refreshShared();
    refreshToolTip();
}

// 启动时工作台先于自动化方案恢复，等变量表加载完成后再清理失效绑定。
void SliderTile::clearMissingVariable()
{
    if (m_variableName.isEmpty() || !m_automation || m_automation->hasUnparsed()
        || m_automation->variables().contains(m_variableName))
        return;
    if (m_profiles) {
        for (int i = 0; i < m_profiles->count(); ++i) {
            if (i != m_profiles->currentIndex()
                && m_profiles->at(i).automation.value("variables").toObject().contains(m_variableName))
                return;
        }
    }
    m_variableName.clear();
    refreshToolTip();
}

void SliderTile::syncCommand(const QByteArray &data, const ModbusConfig *modbus)
{
    syncValue(ControlFeedback::commandValue(data, m_commands, m_commandId, m_command, modbus));
}

bool SliderTile::syncDisplayValue(double value)
{
    if (!std::isfinite(value) || value < m_minimum || value > m_maximum)
        return false;
    if (value == m_value) return true;
    if (m_slider->isSliderDown() || m_sendTimer->isActive() || (m_box->hasFocus() && m_box->findChild<QLineEdit *>()->isModified()))
        return false;
    m_lastSent.clear();
    setValue(value);
    return true;
}

void SliderTile::syncValue(const QString &text)
{
    if (text.isEmpty() || m_slider->isSliderDown())
        return;
    bool ok = false;
    const double value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value))
        return;
    // 被动更新不会产生新的发送，也不能让旧的定时器把反馈值写回设备。
    m_sendTimer->stop();
    const double bounded = qBound(m_minimum, value, m_maximum);
    if (bounded != m_value) {
        m_lastSent.clear();
        setValue(bounded, true);
    }
    if (m_automation && !m_variableName.isEmpty())
        m_automation->setSharedValue(m_variableName, text);
}

void SliderTile::refreshShared()
{
    if (!m_automation || m_variableName.isEmpty() || !m_automation->isKept(m_variableName) || m_slider->isSliderDown()) return;
    const QString text = m_automation->variables().value(m_variableName);
    if (text == valueText())
        return;  // 自己刚写进去的：不能停掉正在攒着要发的那条
    bool ok = false;
    const double value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value) || value == m_value) return;
    m_sendTimer->stop();
    m_lastSent.clear();
    setValue(qBound(m_minimum, value, m_maximum), true);  // 流程改的：平滑滑过去
}

int SliderTile::positionOf(double value) const
{
    const int last = positionCount(m_minimum, m_maximum, m_step);
    return qBound(0, int(std::lround((value - m_minimum) / m_step)), last);
}

double SliderTile::valueAt(int position) const
{
    return qMin(m_maximum, m_minimum + position * m_step);
}

QString SliderTile::noCommandHint()
{
    return tr("尚未设置命令，拖动滑条不会发送。请右键「设置…」填写命令");
}

const Command *SliderTile::boundCommand() const
{
    if (m_commandId.isEmpty() || !m_commands)
        return nullptr;
    const int index = m_commands->indexOf(m_commandId);
    return index < 0 ? nullptr : &m_commands->at(index);
}

bool SliderTile::hasTarget() const
{
    return m_commandId.isEmpty() ? !m_command.isEmpty() : boundCommand() != nullptr;
}

QByteArray SliderTile::payloadFor(const QString &value, QString *error) const
{
    if (m_commandId.isEmpty()) {
        QString command = m_command;
        return command.replace(kPlaceholder, value).toUtf8() + m_lineEnding;
    }
    const Command *bound = boundCommand();
    if (!bound) {
        *error = tr("绑定的指令已经在侧边栏里删掉了，右键「设置…」重新选");
        return {};
    }
    // 复制一份再填值，不改侧边栏里的那条。十六进制指令按 ${value:类型} 编成字节；没写占位符的原样发
    Command command = *bound;
    QString problem;
    if (!command.fill(QStringLiteral("value"), value.toDouble(), value, &problem)) {
        *error = tr("指令「%1」：%2").arg(command.name, problem);
        return {};
    }
    bool ok = false;
    const QByteArray payload = command.payload(&ok);
    if (!ok)
        *error = tr("指令「%1」的十六进制写错了").arg(command.name);
    return payload;
}

void SliderTile::refreshToolTip()
{
    // 鼠标停在滑条、数值框上时显示：会发什么命令
    QString tip;
    if (m_commandId.isEmpty())
        tip = m_command.isEmpty() ? (m_variableName.isEmpty() ? noCommandHint()
                                   : tr("修改共享变量「%1」；没有设置发送命令").arg(m_variableName))
                                  : tr("发送：%1").arg(m_command);
    else if (const Command *bound = boundCommand())
        tip = tr("发送指令「%1」：%2").arg(bound->name, bound->content);
    else
        tip = tr("绑定的指令已经在侧边栏里删掉了，右键「设置…」重新选");
    m_slider->setToolTip(tip);
    m_box->setToolTip(tip);
}

QString SliderTile::valueText() const
{
    return QString::number(m_value, 'f', m_decimals);
}

void SliderTile::applyRange()
{
    // QSignalBlocker：在它活着的这段代码里，这个控件不发信号。改范围时滑条会自己挪位置，不能当成用户拖了去发命令
    const QSignalBlocker blockSlider(m_slider);
    const QSignalBlocker blockBox(m_box);
    const int last = positionCount(m_minimum, m_maximum, m_step);
    m_slider->setRange(0, last);
    m_slider->setSingleStep(1);
    m_slider->setPageStep(qMax(1, last / 10));  // 点滑轨空白处一次跳十分之一
    m_box->setDecimals(m_decimals);
    m_box->setRange(m_minimum, m_maximum);
    m_box->setSingleStep(m_step);
    setValue(qBound(m_minimum, m_value, m_maximum));
}

void SliderTile::setValue(double value, bool animate, bool animateBox)
{
    m_value = value;
    if (!animate || !isVisible() || qFuzzyCompare(m_shownValue + 1.0, value + 1.0)) {
        stopValueAnimation();
        showValue(value, animateBox);
        return;
    }
    m_animateBox = animateBox;
    if (!m_valueAnimation) {
        m_valueAnimation = new QVariantAnimation(this);
        m_valueAnimation->setObjectName(QStringLiteral("sliderValueAnimation"));
        m_valueAnimation->setDuration(300);
        m_valueAnimation->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_valueAnimation, &QVariantAnimation::valueChanged, this,
                [this](const QVariant &shown) { showValue(shown.toDouble(), m_animateBox); });
        connect(m_valueAnimation, &QVariantAnimation::finished, this, [this] { showValue(m_value, m_animateBox); });
    }
    // 从现在显示的位置接着滑(上一段还没滑完又改了值，不会先跳回去)
    m_valueAnimation->stop();
    m_valueAnimation->setStartValue(m_shownValue);
    m_valueAnimation->setEndValue(value);
    m_valueAnimation->start();
}

void SliderTile::showValue(double value, bool updateBox)
{
    m_shownValue = value;
    const QSignalBlocker blockSlider(m_slider);
    m_slider->setValue(positionOf(value));
    if (updateBox) {
        const QSignalBlocker blockBox(m_box);
        m_box->setValue(value);
    }
}

void SliderTile::stopValueAnimation()
{
    if (m_valueAnimation && m_valueAnimation->state() == QAbstractAnimation::Running)
        m_valueAnimation->stop();
}

void SliderTile::sliderMoved(int position)
{
    stopValueAnimation();  // 用户接手了
    m_value = valueAt(position);
    m_shownValue = m_value;
    {
        const QSignalBlocker block(m_box);
        m_box->setValue(m_value);
    }
    emit userValueEdited(m_value);
    if (m_automation && !m_variableName.isEmpty())
        m_automation->setSharedValue(m_variableName, valueText());
    // 正在拖、又没勾「拖动时也发送」：只同步变量，命令等松手才发
    if (m_slider->isSliderDown() && !m_sendWhileDragging)
        return;
    if (hasTarget()) scheduleSend();
}

void SliderTile::valueEdited(double value)
{
    // 框里输入的数可以不在步长的格子上(步长 10 也能填 1234)，原样发；滑条平滑滑到最近的一档，数值框保持用户输入
    setValue(value, true, false);
    emit userValueEdited(m_value);
    if (m_automation && !m_variableName.isEmpty())
        m_automation->setSharedValue(m_variableName, valueText());
    if (hasTarget()) scheduleSend();
}

bool SliderTile::operate(const QJsonValue &value, QString *error)
{
    bool isNumber = value.isDouble();
    double number = value.toDouble();
    if (!isNumber && value.isString())
        number = value.toString().trimmed().toDouble(&isNumber);
    if (!isNumber) {
        if (error) *error = tr("「%1」需要一个数值").arg(title());
        return false;
    }
    if (number < m_minimum || number > m_maximum) {
        if (error) *error = tr("%1 超出「%2」的范围(%3 ~ %4)").arg(value.toVariant().toString(), title())
                                .arg(m_minimum).arg(m_maximum);
        return false;
    }
    if (!hasTarget()) {
        if (error) *error = tr("「%1」还没有设置要发送的命令").arg(title());
        return false;
    }
    // 跟在数值框里输入一样：滑条挪到最近的一档、同步绑定的变量，再按设置的命令立即发送；显示平滑滑过去
    setValue(number, true);
    if (m_automation && !m_variableName.isEmpty())
        m_automation->setSharedValue(m_variableName, valueText());
    m_sendTimer->stop();
    QString problem;
    const QByteArray payload = payloadFor(valueText(), &problem);
    if (!problem.isEmpty()) {
        if (error) *error = problem;
        return false;
    }
    m_lastSent = valueText();
    emit commandRequested(payload);
    return true;
}

void SliderTile::scheduleSend()
{
    // 已经在等了就不重新计时：一直在变的话每 100 ms 发一次，而不是一直推迟到不变了才发
    if (!m_sendTimer->isActive())
        m_sendTimer->start();
}

void SliderTile::sendValue(bool force)
{
    // 还没设置命令、绑定的指令删了、十六进制写错：滑条照样能拖，只是不发。
    // 在滑条旁边浮出一行提示(不弹设置窗口：随手拖一下就弹窗太打扰)
    auto complain = [this](const QString &message) {
        QToolTip::showText(m_slider->mapToGlobal(QPoint(0, m_slider->height())), message, m_slider);
    };
    if (m_commandId.isEmpty() && m_command.isEmpty()) {
        complain(noCommandHint());
        return;
    }
    const QString text = valueText();
    if (text == m_lastSent && !force)
        return;  // 跟上次发的一样(比如来回拖了一圈又回到原处)，不重复发
    QString error;
    const QByteArray payload = payloadFor(text, &error);
    if (!error.isEmpty()) {
        complain(error);
        return;
    }
    m_lastSent = text;
    emit commandRequested(payload);
}

QPoint SliderTile::titlePosition(const QSize &) const
{
    return {12, 8};
}

void SliderTile::titleSizeChanged(const QSize &titleSize)
{
    // 内容区从控件的 (8, 8) 开始，名字从 y = 8 开始，所以上边留出名字的高度再空 2 像素
    if (m_row)  // 基类构造时就会调一次，那时还没建好
        m_row->setContentsMargins(4, titleSize.height() + 2, 4, 0);
}

bool SliderTile::eventFilter(QObject *watched, QEvent *event)
{
    // 滑条、数值框没有焦点时，滚轮事件不给它们(返回 true = 这个事件到此为止)
    if (event->type() == QEvent::Wheel && (watched == m_slider || watched == m_box)
        && !static_cast<QWidget *>(watched)->hasFocus()) {
        event->ignore();
        return true;
    }
    return Tile::eventFilter(watched, event);
}

void SliderTile::fillContextMenu(QMenu *menu)
{
    // 比如设备重启了、刚连上：值没变，但想让设备再收一次
    menu->addAction(tr("重新发送当前值"), this, [this] { sendValue(true); })->setEnabled(hasTarget());
}

void SliderTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(settingsTitle());

    // 数值输入框：范围放得很宽，6 位小数够用
    auto number = [&dialog](double value) {
        auto *box = new NumberBox(&dialog);
        box->setRange(-1e9, 1e9);
        box->setDecimals(6);
        box->setValue(value);
        return box;
    };
    auto *minimum = number(m_minimum);
    auto *maximum = number(m_maximum);
    auto *step = number(m_step);

    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_decimals);
    clearMissingVariable();
    auto *variable = new QComboBox(&dialog);
    variable->setObjectName("sharedVariable");
    variable->setToolTip(tr("与自动化流程或其他控件共享数值，未连接设备时也能联动。"));
    variable->addItem(tr("不绑定变量"), QString());
    if (m_automation) {
        for (auto it = m_automation->variables().cbegin(); it != m_automation->variables().cend(); ++it) {
            variable->addItem(it.key(), it.key());
        }
    }
    if (!m_variableName.isEmpty() && variable->findData(m_variableName) < 0)
        variable->addItem(tr("%1（当前方案不可用）").arg(m_variableName), m_variableName);
    variable->setCurrentIndex(qMax(0, variable->findData(m_variableName)));

    // 发什么：自己填一条命令，或者用侧边栏「指令」里的一条。下拉框每项带着指令编号，空 = 自己填
    auto *source = new QComboBox(&dialog);
    source->addItem(tr("自定义命令"), QString());
    if (m_commands) {
        for (int i = 0; i < m_commands->count(); ++i) {
            const Command &item = m_commands->at(i);
            source->addItem(tr("指令：%1").arg(item.name), item.id);
        }
    }
    if (!m_commandId.isEmpty()) {
        int index = source->findData(m_commandId);
        if (index < 0) {  // 绑定的指令删掉了：列一项出来，不然一打开设置就悄悄换成「自己填写」
            source->addItem(tr("(已删除的指令)"), m_commandId);
            index = source->count() - 1;
        }
        source->setCurrentIndex(index);
    }
    source->setToolTip(tr("使用侧边栏「指令」中的指令：在指令中写 ${value}，发送时替换为滑条的值。\n"
                          "十六进制指令写作 ${value:i16le} 形式，按类型编码为字节(u8 i16le u16be f32le……，可加 *10 等换算)。\n"
                          "在侧边栏修改指令后，滑条发送的内容随之更新"));

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("例如 SPEED ${value}"));
    command->setMinimumWidth(260);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto *trigger = new QComboBox(&dialog);
    trigger->setObjectName(QStringLiteral("sendTrigger"));
    trigger->addItem(tr("仅松开发送"), QStringLiteral("release"));
    trigger->addItem(tr("仅拖动时发送（最多每 100 ms 一条）"), QStringLiteral("change"));
    trigger->addItem(tr("拖动时发送，松开再发送一次"), QStringLiteral("both"));
    trigger->setCurrentIndex(m_sendWhileDragging ? (m_sendOnRelease ? 2 : 1) : 0);
    trigger->setToolTip(tr("键盘、滚轮和数值框提交仍会发送当前值；拖动发送会合并连续变化，松开时补齐最后的值。"));

    // 下面一行实时显示：现在的值填进去会发什么；填错了显示原因
    auto *preview = new QLabel(&dialog);
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    QPushButton *save = buttons->button(QDialogButtonBox::Save);
    save->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);

    auto refresh = [&] {
        QString error = checkRange(minimum->value(), maximum->value(), step->value(), decimals->value());
        const QString id = source->currentData().toString();
        // 用指令时，自己填的命令和行尾用不上，藏起来(行尾跟着指令走，在侧边栏里改)
        form->setRowVisible(command, id.isEmpty());
        form->setRowVisible(ending, id.isEmpty());

        const Command *bound = nullptr;
        if (!id.isEmpty() && m_commands && m_commands->indexOf(id) >= 0)
            bound = &m_commands->at(m_commands->indexOf(id));
        const QString text = id.isEmpty() ? command->text().trimmed() : (bound ? bound->content : QString());
        // 十六进制指令写 ${value:i16le} 这种按类型编成字节；一个占位符都没有的原样发(下面预览里说明)
        const bool hex = bound && bound->format == Command::Format::Hex;
        const bool hexTemplate = hex && bound->hasPlaceholder(QStringLiteral("value"));
        if (error.isEmpty() && !id.isEmpty() && !bound)
            error = tr("这条指令已经在侧边栏里删掉了，换一条");
        else if (error.isEmpty() && !hex && !text.isEmpty() && !text.contains(kPlaceholder))
            error = bound ? tr("指令「%1」中缺少 ${value}：请在侧边栏「指令」中修改，加入 ${value}").arg(bound->name)
                          : tr("命令里要有 ${value}，发送时换成滑条的值");
        QString sample;
        if (error.isEmpty() && !text.isEmpty()) {
            const double value = qBound(minimum->value(), m_value, maximum->value());
            const QString valueText = QString::number(value, 'f', decimals->value());
            if (hexTemplate) {
                Command filled = *bound;
                QString problem;
                bool ok = filled.fill(QStringLiteral("value"), valueText.toDouble(), valueText, &problem);
                const QByteArray bytes = ok ? filled.payload(&ok) : QByteArray();
                if (!ok)
                    error = problem.isEmpty() ? tr("指令「%1」的十六进制写错了").arg(bound->name)
                                              : tr("指令「%1」：%2").arg(bound->name, problem);
                else
                    sample = QString::fromLatin1(bytes.toHex(' ').toUpper());
            } else {
                sample = text;
                sample.replace(kPlaceholder, valueText);
            }
        }
        if (error.isEmpty()) {
            if (text.isEmpty())
                preview->setText(tr("尚未配置命令：拖动滑条不会发送数据"));
            else if (hex && !hexTemplate)
                preview->setText(tr("十六进制指令中没有 ${value:类型}，每次将原样发送：%1。"
                                    "如需填值，请写作 AA 55 ${value:i16le} 等形式").arg(text));
            else
                preview->setText(tr("现在的值会发送：%1").arg(sample));
        } else {
            preview->setText(error);
        }
        // 平时是灰色小字(note)，填错了变红(hintError)。属性改了要让样式表重新套一遍
        preview->setProperty("role", error.isEmpty() ? "note" : "hintError");
        Theme::repolish(preview);
        save->setEnabled(error.isEmpty());
    };
    for (QDoubleSpinBox *box : {minimum, maximum, step})
        connect(box, &QDoubleSpinBox::valueChanged, &dialog, refresh);
    connect(decimals, &QSpinBox::valueChanged, &dialog, refresh);
    connect(command, &QLineEdit::textChanged, &dialog, refresh);
    connect(source, &QComboBox::currentIndexChanged, &dialog, refresh);

    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(tr("步长"), step);
    form->addRow(tr("小数位数"), decimals);
    auto *feedback = ControlFeedback::channelEditor(&dialog, m_feedbackStore, m_feedbackChannel);
    form->addRow(tr("发送"), source);
    form->addRow(tr("命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("发送时机"), trigger);
    form->addRow(tr("静态反馈"), feedback);
    form->addRow(preview);
    auto *advanced = new QToolButton(&dialog);
    advanced->setObjectName("advancedSettings");
    advanced->setText(tr("高级设置"));
    advanced->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    advanced->setAutoRaise(true);
    advanced->setCheckable(true);
    advanced->setChecked(!m_variableName.isEmpty());
    form->addRow(advanced);
    form->addRow(tr("共享变量"), variable);
    auto showAdvanced = [=](bool expanded) {
        advanced->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        form->setRowVisible(variable, expanded);
    };
    connect(advanced, &QToolButton::toggled, &dialog, showAdvanced);
    showAdvanced(advanced->isChecked());
    form->addRow(buttons);
    refresh();  // 表单排好之后再刷一次：要按选的发送方式藏起不用的行

    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString feedbackName = feedback->currentText().trimmed();
    const bool feedbackChanged = feedbackName != m_feedbackChannel;
    m_feedbackChannel = feedbackName;

    m_minimum = minimum->value();
    m_maximum = maximum->value();
    m_step = step->value();
    m_decimals = decimals->value();
    m_variableName = variable->currentData().toString();
    if (m_automation && !m_variableName.isEmpty())
        m_automation->share(m_variableName);  // 绑定了就是共享的：拖滑条改的值流程读得到，流程改的滑条跟着变
    m_commandId = source->currentData().toString();
    m_command = command->text().trimmed();  // 选了指令也留着自己填的，切回「自己填写」时还在
    m_lineEnding = ending->currentData().toByteArray();
    m_sendWhileDragging = trigger->currentData().toString() != QLatin1String("release");
    m_sendOnRelease = trigger->currentData().toString() != QLatin1String("change");
    m_explicitTrigger = true;
    m_sendTimer->stop();
    m_lastSent.clear();  // 命令可能改了：下次值变了一定发
    refreshToolTip();
    applyRange();
    refreshShared();
    if (feedbackChanged)
        syncValue(ControlFeedback::currentValue(m_feedbackStore, m_feedbackChannel));
}

// 保存：{"min": 0, "max": 100, "step": 1, "decimals": 0, "command": "SPEED ${value}", "lineEnding": "\r\n",
//        "commandId": "", "sendWhileDragging": false, "value": 50}
// commandId：绑定的侧边栏指令的编号，空 = 用 command 自己填的命令(老版本存的布局没有这一项，也是空)
// 现在的值也存：重启后滑条停在上次的位置(只显示，不会自己发给设备)
QJsonObject SliderTile::saveSettings() const
{
    return {
        {"min", m_minimum},
        {"max", m_maximum},
        {"step", m_step},
        {"decimals", m_decimals},
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"commandId", m_commandId},
        {"variable", m_variableName},
        {"feedbackChannel", m_feedbackChannel},
        {"sendWhileDragging", m_sendWhileDragging},
        {"sendTrigger", m_explicitTrigger ? (m_sendWhileDragging ? (m_sendOnRelease ? "both" : "change") : "release") : "legacy"},
        {"value", m_value},
    };
}

void SliderTile::loadSettings(const QJsonObject &settings)
{
    const double minimum = settings.value("min").toDouble(0);
    const double maximum = settings.value("max").toDouble(100);
    const double step = settings.value("step").toDouble(1);
    const int decimals = qBound(0, settings.value("decimals").toInt(0), 6);
    if (checkRange(minimum, maximum, step, decimals).isEmpty()) {  // 手改坏了：保留默认的 0 ~ 100
        m_minimum = minimum;
        m_maximum = maximum;
        m_step = step;
        m_decimals = decimals;
    }
    m_command = settings.value("command").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_feedbackChannel = settings.value("feedbackChannel").toString().trimmed();
    m_commandId = settings.value("commandId").toString();
    m_variableName = settings.value("variable").toString();
    m_sendTimer->stop();
    m_lastSent.clear();
    m_sendWhileDragging = settings.value("sendWhileDragging").toBool(false);
    m_sendOnRelease = true;
    const QString trigger = settings.value("sendTrigger").toString();
    m_explicitTrigger = trigger == QLatin1String("release") || trigger == QLatin1String("change") || trigger == QLatin1String("both");
    if (m_explicitTrigger) {
        m_sendWhileDragging = trigger != QLatin1String("release");
        m_sendOnRelease = trigger != QLatin1String("change");
    }
    m_value = settings.value("value").toDouble(m_minimum);
    refreshToolTip();
    applyRange();
    refreshShared();
}

#include "ui/buttontile.h"

#include <QColorDialog>
#include <QComboBox>
#include <QApplication>
#include <QMouseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPainter>
#include <QPixmap>
#include <QConicalGradient>
#include <QPainterPath>
#include <QToolTip>
#include <QVariantAnimation>

#include <cmath>
#include <QtMath>

#include "data/commandstore.h"
#include "automation/automationstore.h"
#include "ui/lineending.h"
#include "ui/theme.h"

// 绑定的流程运行中：一段亮光沿按钮边框绕圈流动(锥形渐变描边)，盖在按钮上，不挡鼠标。
// 颜色跟按钮一致：预设样式取主题色，自定义颜色取用户选的
class FlowRunningRing : public QWidget
{
public:
    explicit FlowRunningRing(QPushButton *button)
        : QWidget(button)
        , m_button(button)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        m_animation.setStartValue(0.0);
        m_animation.setEndValue(360.0);
        m_animation.setDuration(1800);
        m_animation.setLoopCount(-1);
        QObject::connect(&m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &angle) {
            m_angle = angle.toReal();
            update();
        });
        button->installEventFilter(this);
        hide();
    }

    void setRunning(bool running, const QColor &color)
    {
        m_color = color;
        m_running = running;
        if (running) {
            setGeometry(m_button->rect());
            raise();
            show();
            if (m_animation.state() != QAbstractAnimation::Running) m_animation.start();
        } else {
            m_animation.stop();
            hide();
        }
        update();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_button && event->type() == QEvent::Resize) setGeometry(m_button->rect());
        // 不在当前页(看不见)时停下动画，省得白白重绘
        if (watched == m_button && event->type() == QEvent::Hide && m_animation.state() == QAbstractAnimation::Running)
            m_animation.pause();
        if (watched == m_button && event->type() == QEvent::Show && m_running
            && m_animation.state() == QAbstractAnimation::Paused)
            m_animation.resume();
        return QWidget::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF frame = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
        QPainterPath path;
        path.addRoundedRect(frame, 6, 6);
        auto withAlpha = [](QColor color, qreal alpha) { color.setAlphaF(alpha); return color; };

        // 1. 底色呼吸：一转两次明暗，字始终看得清
        const qreal breath = 0.5 + 0.5 * std::sin(qDegreesToRadians(m_angle * 2));
        painter.fillPath(path, withAlpha(m_color, 0.08 + 0.14 * breath));

        // 2. 整圈淡色描边
        painter.setPen(QPen(withAlpha(m_color, 0.45), 2));
        painter.drawPath(path);

        // 3. 绕圈的光带：先画宽而淡的光晕，再画细而亮的光带，头部接近白色、拖尾渐隐
        const QColor head = m_color.lighter(175);
        auto sweep = [&](qreal alpha) {
            QConicalGradient gradient(frame.center(), -m_angle);
            gradient.setColorAt(0.0, withAlpha(head, alpha));
            gradient.setColorAt(0.06, withAlpha(m_color, alpha));
            gradient.setColorAt(0.32, withAlpha(m_color, 0.0));
            gradient.setColorAt(0.5, withAlpha(m_color, 0.0));  // 对面再来一段，两段光对称绕圈
            gradient.setColorAt(0.5001, withAlpha(head, alpha));
            gradient.setColorAt(0.56, withAlpha(m_color, alpha));
            gradient.setColorAt(0.82, withAlpha(m_color, 0.0));
            gradient.setColorAt(1.0, withAlpha(m_color, 0.0));
            return QBrush(gradient);
        };
        painter.setClipPath(path);  // 光晕只往按钮里面散
        painter.setPen(QPen(sweep(0.35), 9));
        painter.drawPath(path);
        painter.setClipping(false);
        painter.setPen(QPen(sweep(1.0), 3));
        painter.drawPath(path);
    }

private:
    QPushButton *m_button;
    QVariantAnimation m_animation;
    QColor m_color;
    qreal m_angle = 0;
    bool m_running = false;
};

ButtonTile::ButtonTile(const QString &title, CommandStore *commands, QWidget *parent)
    : Tile(title, parent)
    , m_button(new QPushButton(this))
    , m_commands(commands)
    , m_label(tr("按钮"))
{
    m_button->setObjectName(QStringLiteral("commandButton"));
    m_button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);  // 撑满整个控件
    connect(m_button, &QPushButton::pressed, this, [this] {
        if (m_trigger == QLatin1String("release") || m_pressActive || !hasAction()) return;
        m_pressActive = true;
        press();
    });
    connect(m_button, &QPushButton::released, this, [this] {
        // 离开按钮时 Qt 也发 released；物理松手由 eventFilter 兜底，程序调用/键盘则在这里完成。
        if (!(QApplication::mouseButtons() & Qt::LeftButton)) finishPress();
    });
    connect(m_button, &QPushButton::clicked, this, [this] {
        if (m_trigger == QLatin1String("release") || !hasAction()) press();
    });
    setDragHandle(m_button);  // 按住按钮移动就是拖控件(见 Tile::setDragHandle)

    // 侧边栏里改了、删了指令：按钮上的字(可能用的是指令名字)和提示跟着变
    if (m_commands)
        connect(m_commands, &CommandStore::changed, this, &ButtonTile::refreshButton);

    enableSettings();
    setContent(m_button);
    refreshButton();
}

void ButtonTile::setAutomationStore(Automation::AutomationStore *store)
{
    m_automation = store;
    if (store) connect(store, &Automation::AutomationStore::flowsChanged, this, &ButtonTile::refreshButton);
    refreshButton();
}

void ButtonTile::setRunningFlowId(const QString &id)
{
    if (id == m_runningFlowId) return;
    m_runningFlowId = id;
    refreshButton();
}

const Command *ButtonTile::boundCommand() const
{
    if (m_commandId.isEmpty() || !m_commands)
        return nullptr;
    const int index = m_commands->indexOf(m_commandId);
    return index < 0 ? nullptr : &m_commands->at(index);
}

QString ButtonTile::displayLabel() const
{
    if (!m_label.isEmpty())
        return m_label;
    if (!m_flowId.isEmpty() && m_automation) {
        if (const Automation::Flow *flow = m_automation->findFlow(m_flowId)) return flow->name;
    }
    if (const Command *bound = boundCommand())
        return bound->name;
    return tr("按钮");
}

void ButtonTile::press()
{
    if (!m_flowId.isEmpty()) {
        if (flowRunning()) {
            if (m_whileRunning == QLatin1String("stop")) emit flowStopRequested(m_flowId);
            return;
        }
        if (m_automation && m_automation->findFlow(m_flowId)) emit flowRequested(m_flowId);
        else openSettings();
        return;
    }
    if (m_commandId.isEmpty()) {
        if (m_command.isEmpty()) {
            openSettings();  // 还没设置命令，先去设置
            return;
        }
        emit commandRequested(m_command.toUtf8() + m_lineEnding);
        return;
    }

    const Command *bound = boundCommand();
    if (!bound) {
        openSettings();  // 绑定的指令删掉了：打开设置重新选(设置里会显示「已删除的指令」)
        return;
    }
    bool ok = false;
    const QByteArray payload = bound->payload(&ok);
    if (!ok) {
        // 十六进制写错了：按钮下面浮出一行提示，不发
        QToolTip::showText(m_button->mapToGlobal(QPoint(0, m_button->height())),
                           tr("指令「%1」的十六进制格式有误，请在侧边栏「指令」中修改").arg(bound->name), m_button);
        return;
    }
    emit commandRequested(payload);
}

bool ButtonTile::operate(const QJsonValue &, QString *error)
{
    if (!hasAction()) {
        if (error) *error = tr("「%1」还没有设置命令或流程").arg(title());
        return false;
    }
    if (const Command *bound = m_flowId.isEmpty() && !m_commandId.isEmpty() ? boundCommand() : nullptr) {
        bool ok = false;
        bound->payload(&ok);
        if (!ok) {
            if (error) *error = tr("指令「%1」的十六进制格式有误").arg(bound->name);
            return false;
        }
    }
    // 跟点一下一样：按下发的命令，设了松开时的命令也接着发
    press();
    if (m_flowId.isEmpty() && m_trigger == QLatin1String("both"))
        sendReleaseCommand();
    return true;
}

bool ButtonTile::hasAction() const
{
    if (!m_flowId.isEmpty()) return m_automation && m_automation->findFlow(m_flowId);
    return m_commandId.isEmpty() ? !m_command.isEmpty() : boundCommand() != nullptr;
}

void ButtonTile::sendReleaseCommand()
{
    if (m_releaseCommandId.isEmpty()) {
        if (!m_releaseCommand.isEmpty()) emit commandRequested(m_releaseCommand.toUtf8() + m_releaseEnding);
        return;
    }
    const int index = m_commands ? m_commands->indexOf(m_releaseCommandId) : -1;
    bool ok = false;
    const QByteArray payload = index >= 0 ? m_commands->at(index).payload(&ok) : QByteArray();
    if (ok) emit commandRequested(payload);
    else QToolTip::showText(m_button->mapToGlobal(QPoint(0, m_button->height())),
                           tr("松开指令已删除或格式错误，请重新设置"), m_button);
}

void ButtonTile::finishPress()
{
    if (!m_pressActive) return;
    m_pressActive = false;
    if (m_trigger == QLatin1String("both")) sendReleaseCommand();
}

bool ButtonTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_button && m_trigger != QLatin1String("release")) {
        if (event->type() == QEvent::MouseButtonRelease
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) finishPress();
        if (event->type() == QEvent::Hide || event->type() == QEvent::UngrabMouse
            || event->type() == QEvent::WindowDeactivate || event->type() == QEvent::FocusOut
            || (event->type() == QEvent::EnabledChange && !m_button->isEnabled())) finishPress();
    }
    return Tile::eventFilter(watched, event);
}

// 自定义颜色：跟 theme.qss 里几种预设样式同样的写法(浅底 + 同色边框，按下时实色)，颜色换成用户选的。
// 只设颜色，圆角、字号、运行中加粗边框这些仍由 theme.qss 管
static QString customToneStyle(const QColor &color)
{
    auto rgba = [&color](double alpha) {
        return QStringLiteral("rgba(%1, %2, %3, %4)").arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
    };
    // 按下时实色底：按亮度选深色或浅色字
    const double luminance = (0.299 * color.red() + 0.587 * color.green() + 0.114 * color.blue()) / 255.0;
    const QString pressedText = luminance > 0.6 ? QStringLiteral("rgba(0, 0, 0, 0.87)") : QStringLiteral("rgb(255, 255, 255)");
    return QStringLiteral("QPushButton#commandButton { background: %1; border-color: %2; }"
                          "QPushButton#commandButton:hover { background: %3; }"
                          "QPushButton#commandButton:pressed { background: %2; color: %4; }")
        .arg(rgba(0.22), color.name(), rgba(0.34), pressedText);
}

static void showSwatch(QPushButton *button, const QColor &color)
{
    QPixmap swatch(28, 14);
    swatch.fill(Qt::transparent);
    QPainter painter(&swatch);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(0, 0, 28, 14), 3, 3);
    painter.end();
    button->setIcon(swatch);
    button->setIconSize(swatch.size());
    button->setText(color.name());
    button->setProperty("color", color.name());
}

void ButtonTile::refreshButton()
{
    // 按下即发的按钮不再兼作拖动把手，避免移动控件时误发送按下指令。
    setDragHandle(m_trigger == QLatin1String("release") ? m_button : nullptr);
    m_button->installEventFilter(this);
    m_button->setText(displayLabel());
    const bool custom = m_tone == QLatin1String("custom") && m_color.isValid();
    m_button->setProperty("tone", m_tone == QLatin1String("default") || custom ? QVariant() : QVariant(m_tone));
    m_button->setStyleSheet(custom ? customToneStyle(m_color) : QString());
    if (!m_ring && flowRunning()) m_ring = new FlowRunningRing(m_button);
    if (m_ring) {
        const QString key = m_tone == QLatin1String("default") || custom ? QStringLiteral("accent") : m_tone;
        m_ring->setRunning(flowRunning(), custom ? m_color : Theme::color(key));
    }
    m_button->setProperty("flowRunning", flowRunning());
    Theme::repolish(m_button);
    QString tip;
    if (!m_flowId.isEmpty())
        tip = m_automation && m_automation->findFlow(m_flowId)
                  ? (flowRunning() ? (m_whileRunning == QLatin1String("stop")
                                          ? tr("流程「%1」正在运行，单击停止").arg(m_automation->findFlow(m_flowId)->name)
                                          : tr("流程「%1」正在运行").arg(m_automation->findFlow(m_flowId)->name))
                                   : tr("运行流程「%1」").arg(m_automation->findFlow(m_flowId)->name))
                  : tr("绑定的流程已删除，单击重新选择");
    else if (m_commandId.isEmpty())
        tip = m_command.isEmpty() ? tr("尚未设置命令，单击进行设置") : tr("发送：%1").arg(m_command);
    else if (const Command *bound = boundCommand())
        tip = tr("发送指令「%1」：%2").arg(bound->name, bound->content);
    else
        tip = tr("绑定的指令已在侧边栏中删除，单击重新选择");
    if (m_trigger == QLatin1String("both")) tip += tr("\n按下执行上面的动作；松开发送：%1").arg(m_releaseCommandId.isEmpty() ? m_releaseCommand : tr("绑定的指令"));
    m_button->setToolTip(tip + (m_trigger == QLatin1String("release") ? tr("\n松开触发；按住拖动可以移动") : tr("\n按下触发；从控件边缘拖动可以移动")));
}

// 设置对话框：现做现用，exec() 会等用户点了确定或取消才返回
void ButtonTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("按钮设置"));

    auto *label = new QLineEdit(m_label, &dialog);
    label->setMinimumWidth(240);
    auto *tone = new QComboBox(&dialog);
    tone->setObjectName(QStringLiteral("buttonTone"));
    tone->addItem(tr("默认（强调色）"), QStringLiteral("default"));
    tone->addItem(tr("成功（绿色）"), QStringLiteral("success"));
    tone->addItem(tr("警示（琥珀）"), QStringLiteral("warning"));
    tone->addItem(tr("危险（红色）"), QStringLiteral("danger"));
    tone->addItem(tr("自定义颜色"), QStringLiteral("custom"));
    tone->setCurrentIndex(qMax(0, tone->findData(m_tone)));
    auto *color = new QPushButton(&dialog);
    color->setObjectName(QStringLiteral("buttonColor"));
    showSwatch(color, m_color.isValid() ? m_color : Theme::color(QStringLiteral("accent")));
    connect(color, &QPushButton::clicked, &dialog, [&dialog, color] {
        const QColor picked = QColorDialog::getColor(QColor(color->property("color").toString()), &dialog, tr("按钮颜色"));
        if (picked.isValid()) showSwatch(color, picked);
    });
    auto *action = new QComboBox(&dialog);
    action->addItem(tr("发送指令"));
    action->addItem(tr("运行自动化流程"));
    action->setCurrentIndex(m_flowId.isEmpty() ? 0 : 1);
    auto *flow = new QComboBox(&dialog);
    if (m_automation) {
        for (const Automation::Flow &item : m_automation->flows())
            flow->addItem(item.name, item.id);
    }
    if (!m_flowId.isEmpty() && flow->findData(m_flowId) < 0)
        flow->addItem(tr("原流程已删除"), m_flowId);
    flow->setCurrentIndex(flow->findData(m_flowId));
    auto *whileRunning = new QComboBox(&dialog);
    whileRunning->setObjectName(QStringLiteral("buttonWhileRunning"));
    whileRunning->addItem(tr("停止流程"), QStringLiteral("stop"));
    whileRunning->addItem(tr("不响应"), QStringLiteral("ignore"));
    whileRunning->setCurrentIndex(qMax(0, whileRunning->findData(m_whileRunning)));
    whileRunning->setToolTip(tr("流程运行期间再次点击按钮时的动作。停止时先执行流程的收尾步骤"));

    // 发什么：自己填一条命令，或者用侧边栏「指令」里的一条。下拉框每项带着指令编号(itemData)，空 = 自己填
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
    source->setToolTip(tr("使用侧边栏「指令」中的指令：在侧边栏修改指令后，按钮发送的内容随之更新"));

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("例如 STOP"));
    command->setMinimumWidth(240);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto *trigger = new QComboBox(&dialog);
    trigger->setObjectName(QStringLiteral("buttonTrigger"));
    trigger->addItem(tr("松开触发"), QStringLiteral("release"));
    trigger->addItem(tr("按下触发"), QStringLiteral("press"));
    trigger->addItem(tr("按下和松开分别触发"), QStringLiteral("both"));
    trigger->setCurrentIndex(trigger->findData(m_trigger));
    auto *releaseSource = new QComboBox(&dialog);
    releaseSource->setObjectName(QStringLiteral("releaseCommandSource"));
    releaseSource->addItem(tr("自定义命令"), QString());
    if (m_commands) for (int i = 0; i < m_commands->count(); ++i)
        releaseSource->addItem(m_commands->at(i).name, m_commands->at(i).id);
    if (!m_releaseCommandId.isEmpty() && releaseSource->findData(m_releaseCommandId) < 0)
        releaseSource->addItem(tr("（已删除的指令）"), m_releaseCommandId);
    releaseSource->setCurrentIndex(qMax(0, releaseSource->findData(m_releaseCommandId)));
    auto *releaseCommand = new QLineEdit(m_releaseCommand, &dialog);
    releaseCommand->setObjectName(QStringLiteral("releaseCommand"));
    releaseCommand->setPlaceholderText(tr("例如 OFF；留空则松开不发送"));
    auto *releaseEnding = new QComboBox(&dialog);
    LineEnding::populate(releaseEnding, m_releaseEnding);

    // 下面一行实时显示：点按钮会发什么；选了删掉的指令显示原因
    auto *preview = new QLabel(&dialog);
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    QPushButton *ok = buttons->button(QDialogButtonBox::Save);
    ok->setText(tr("保存"));
    ok->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);

    auto refresh = [&] {
        form->setRowVisible(color, tone->currentData().toString() == QLatin1String("custom"));
        const bool both = trigger->currentData().toString() == QLatin1String("both");
        form->setRowVisible(releaseSource, both);
        form->setRowVisible(releaseCommand, both && releaseSource->currentData().toString().isEmpty());
        form->setRowVisible(releaseEnding, both && releaseSource->currentData().toString().isEmpty());
        qobject_cast<QLabel *>(form->labelForField(action))->setText(both ? tr("按下动作") : tr("执行动作"));
        qobject_cast<QLabel *>(form->labelForField(source))->setText(both ? tr("按下发送") : tr("发送"));
        qobject_cast<QLabel *>(form->labelForField(command))->setText(both ? tr("按下命令") : tr("命令"));
        QString releaseError;
        const QString releaseId = releaseSource->currentData().toString();
        if (both && !releaseId.isEmpty()) {
            const int index = m_commands ? m_commands->indexOf(releaseId) : -1;
            bool valid = false;
            if (index >= 0) m_commands->at(index).payload(&valid);
            if (!valid) releaseError = tr("松开指令已删除或格式错误，请重新选择");
        }
        const bool runFlow = action->currentIndex() == 1;
        form->setRowVisible(flow, runFlow);
        form->setRowVisible(whileRunning, runFlow);
        form->setRowVisible(source, !runFlow);
        form->setRowVisible(command, !runFlow && source->currentData().toString().isEmpty());
        form->setRowVisible(ending, !runFlow && source->currentData().toString().isEmpty());
        if (runFlow) {
            const QString id = flow->currentData().toString();
            const Automation::Flow *chosen = m_automation ? m_automation->findFlow(id) : nullptr;
            preview->setText(chosen ? tr("点按钮运行流程：%1").arg(chosen->name) : tr("请选择现有流程"));
            if (!releaseError.isEmpty()) preview->setText(releaseError);
            ok->setEnabled(chosen != nullptr && releaseError.isEmpty());
            return;
        }
        const QString id = source->currentData().toString();
        // 用指令时，自己填的命令和行尾用不上，藏起来(行尾跟着指令走，在侧边栏里改)
        form->setRowVisible(command, id.isEmpty());
        form->setRowVisible(ending, id.isEmpty());

        const Command *bound = nullptr;
        if (!id.isEmpty() && m_commands && m_commands->indexOf(id) >= 0)
            bound = &m_commands->at(m_commands->indexOf(id));
        // 按钮文字留空：绑定指令时显示指令名字。提示文字(placeholder)告诉用户留空会显示什么
        label->setPlaceholderText(bound ? tr("留空就显示「%1」").arg(bound->name) : tr("按钮"));

        QString error = releaseError;
        if (!id.isEmpty() && !bound)
            error = tr("这条指令已经在侧边栏里删掉了，换一条");
        if (error.isEmpty()) {
            if (bound)
                preview->setText(tr("点按钮发送：%1").arg(bound->content));
            else if (command->text().trimmed().isEmpty())
                preview->setText(tr("尚未配置命令：点击按钮将打开设置窗口"));
            else
                preview->setText(tr("点按钮发送：%1").arg(command->text().trimmed()));
        } else {
            preview->setText(error);
        }
        // 平时是灰色小字(note)，出错变红(hintError)。属性改了要让样式表重新套一遍
        preview->setProperty("role", error.isEmpty() ? "note" : "hintError");
        Theme::repolish(preview);
        ok->setEnabled(error.isEmpty());
    };
    connect(tone, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(trigger, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(releaseSource, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(source, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(action, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(flow, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(command, &QLineEdit::textChanged, &dialog, refresh);

    form->addRow(tr("按钮文字"), label);
    form->addRow(tr("按钮样式"), tone);
    form->addRow(tr("按钮颜色"), color);
    form->addRow(tr("触发时机"), trigger);
    form->addRow(tr("执行动作"), action);
    form->addRow(tr("流程"), flow);
    form->addRow(tr("运行中再次点击"), whileRunning);
    form->addRow(tr("发送"), source);
    form->addRow(tr("命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("松开发送"), releaseSource);
    form->addRow(tr("松开命令"), releaseCommand);
    form->addRow(tr("松开行尾"), releaseEnding);
    form->addRow(preview);
    form->addRow(buttons);
    refresh();  // 表单排好之后再刷一次：要按选的发送方式藏起不用的行

    if (dialog.exec() != QDialog::Accepted)
        return;

    finishPress();
    m_trigger = trigger->currentData().toString();
    m_releaseCommandId = releaseSource->currentData().toString();
    m_releaseCommand = releaseCommand->text().trimmed();
    m_releaseEnding = releaseEnding->currentData().toByteArray();
    m_commandId = source->currentData().toString();
    m_flowId = action->currentIndex() == 1 ? flow->currentData().toString() : QString();
    m_whileRunning = whileRunning->currentData().toString();
    m_tone = tone->currentData().toString();
    if (m_tone == QLatin1String("custom")) m_color = QColor(color->property("color").toString());
    m_label = label->text().trimmed();
    if (!m_flowId.isEmpty() && m_label == tr("按钮")) m_label.clear();
    if (m_label.isEmpty() && m_commandId.isEmpty() && m_flowId.isEmpty())
        m_label = tr("按钮");  // 没绑定指令时空着没意义，跟以前一样写「按钮」
    m_command = command->text().trimmed();  // 选了指令也留着自己填的，切回「自己填写」时还在
    m_lineEnding = ending->currentData().toByteArray();
    refreshButton();
}

// 保存：{"label": "停止", "command": "STOP", "lineEnding": "\r\n", "commandId": ""}
// commandId：绑定的侧边栏指令的编号，空 = 用 command 自己填的命令(老版本存的布局没有这一项，也是空)。
// label 空 = 显示绑定的指令名字
QJsonObject ButtonTile::saveSettings() const
{
    return {
        {"label", m_label},
        {"tone", m_tone},
        {"color", m_color.isValid() ? m_color.name() : QString()},
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"commandId", m_commandId},
        {"flowId", m_flowId},
        {"whileRunning", m_whileRunning},
        {"trigger", m_trigger},
        {"releaseCommandId", m_releaseCommandId},
        {"releaseCommand", m_releaseCommand},
        {"releaseEnding", QString::fromLatin1(m_releaseEnding)},
    };
}

void ButtonTile::loadSettings(const QJsonObject &settings)
{
    finishPress();
    m_trigger = settings.value("trigger").toString(QStringLiteral("release"));
    if (m_trigger != QLatin1String("press") && m_trigger != QLatin1String("both")) m_trigger = QStringLiteral("release");
    m_releaseCommandId = settings.value("releaseCommandId").toString();
    m_releaseCommand = settings.value("releaseCommand").toString();
    m_releaseEnding = settings.value("releaseEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_label = settings.value("label").toString(m_label);
    m_color = QColor(settings.value("color").toString());
    if (!m_color.isValid()) m_color = QColor();
    // 只给了颜色没给样式：就是自定义颜色
    m_tone = settings.value("tone").toString(m_color.isValid() ? QStringLiteral("custom") : QStringLiteral("default"));
    if (m_tone == QLatin1String("custom") && !m_color.isValid()) m_tone = QStringLiteral("default");
    if (m_tone != QLatin1String("success") && m_tone != QLatin1String("warning")
        && m_tone != QLatin1String("danger") && m_tone != QLatin1String("custom"))
        m_tone = QStringLiteral("default");
    m_command = settings.value("command").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_commandId = settings.value("commandId").toString();
    m_flowId = settings.value("flowId").toString();
    // 老布局没有这一项：保持原来的行为(运行中再点不响应)；新加的按钮默认停止
    m_whileRunning = settings.value("whileRunning").toString(QStringLiteral("ignore")) == QLatin1String("stop")
                         ? QStringLiteral("stop") : QStringLiteral("ignore");
    refreshButton();
}

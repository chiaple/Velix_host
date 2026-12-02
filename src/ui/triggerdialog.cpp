#include "ui/triggerdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

#include <vector>

#include "analysis/measure.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/helptext.h"

namespace TriggerDialog {

namespace {
QString tr(const char *text)
{
    return QCoreApplication::translate("TriggerDialog", text);
}
} // namespace

double middleLevel(const ChannelStore *store, const TimeWindow *window, int channel)
{
    if (channel < 0 || channel >= store->count())
        return 0.0;
    const TimeWindow::Range range = window->currentRange();
    std::vector<float> samples;
    samples.reserve(size_t(range.count));
    store->channel(channel).samples.forEach(range.first, range.count, [&](float v) { samples.push_back(v); });
    const Measure::Result result = Measure::compute(samples, false);
    return result.count > 0 ? (result.max + result.min) / 2.0 : 0.0;
}

bool edit(QWidget *parent, ChannelStore *store, TimeWindow *window, int preferredChannel)
{
    TimeWindow::Trigger trigger = window->trigger();
    const bool fresh = trigger.channel < 0 || trigger.channel >= store->count();  // 还没设过(或者那个通道没了)
    if (fresh) {
        trigger.channel = preferredChannel >= 0 && preferredChannel < store->count() ? preferredChannel : 0;
        trigger.level = middleLevel(store, window, trigger.channel);
    }

    QDialog dialog(parent);
    dialog.setWindowTitle(tr("触发设置"));

    auto *note = new QLabel(tr("跟示波器的触发一样：信号每次穿过触发电平，就把那一刻画在横轴的同一个位置，"
                               "周期信号就定住不滚动了。所有示波器共用一个触发。"),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *channel = new QComboBox(&dialog);
    for (int i = 0; i < store->count(); ++i)
        channel->addItem(store->channel(i).name, i);
    if (store->count() == 0)
        channel->addItem(tr("暂无通道(连接后选择)"), -1);
    channel->setCurrentIndex(qMax(0, channel->findData(trigger.channel)));

    auto *edge = new QComboBox(&dialog);
    edge->addItem(tr("上升沿"), int(EdgeTrigger::Rising));
    edge->addItem(tr("下降沿"), int(EdgeTrigger::Falling));
    edge->addItem(tr("双边沿"), int(EdgeTrigger::Either));
    edge->setToolTip(tr("双边沿会在上升沿和下降沿都触发"));
    edge->setCurrentIndex(edge->findData(int(trigger.edge)));

    // 电平可以是任意大小的数：范围放得很宽，小数位给够
    auto *level = new QDoubleSpinBox(&dialog);
    level->setRange(-1e12, 1e12);
    level->setDecimals(6);
    level->setValue(trigger.level);
    level->setMinimumWidth(160);
    auto *middle = new QPushButton(tr("设为中值"), &dialog);
    middle->setToolTip(tr("设成这个通道现在画面上最大值和最小值的中间"));
    QObject::connect(middle, &QPushButton::clicked, &dialog, [=] {
        level->setValue(middleLevel(store, window, channel->currentData().toInt()));
    });
    auto *levelRow = new QHBoxLayout;
    levelRow->addWidget(level, 1);
    levelRow->addWidget(middle);

    auto *hysteresis = new QDoubleSpinBox(&dialog);
    hysteresis->setRange(0.0, 1e12);
    hysteresis->setDecimals(6);
    hysteresis->setValue(trigger.hysteresis);
    auto *hysteresisHint = new QLabel(tr("信号须先回退到电平另一侧超过此幅度，下一次穿越才计入。\n"
                                         "信号含噪声、在电平附近反复跳变时可适当填写，0 = 不使用"),
                                      &dialog);
    hysteresisHint->setProperty("role", "hint");
    HelpText::attach(hysteresisHint);

    // 按脉宽触发：两次穿过电平之间那一段(脉冲)宽于 / 窄于多少才算。设了 Δt 按毫秒填，没设按帧
    const bool timed = window->hasFrameInterval();
    const double framesPerUnit = timed ? 1000.0 / window->frameIntervalUs() : 1.0;  // 1 ms 是多少帧
    auto *widthCondition = new QComboBox(&dialog);
    widthCondition->setObjectName(QStringLiteral("triggerWidthCondition"));
    widthCondition->addItem(tr("不限"), int(EdgeTrigger::AnyWidth));
    widthCondition->setToolTip(tr("选择「不限」时为普通边沿触发"));
    widthCondition->addItem(tr("脉宽大于"), int(EdgeTrigger::Longer));
    widthCondition->addItem(tr("脉宽小于"), int(EdgeTrigger::Shorter));
    widthCondition->setCurrentIndex(qMax(0, widthCondition->findData(int(trigger.widthCondition))));
    auto *width = new QDoubleSpinBox(&dialog);
    width->setObjectName(QStringLiteral("triggerWidth"));
    width->setRange(timed ? 0.001 : 1.0, 1e9);
    width->setDecimals(timed ? 3 : 1);
    width->setSuffix(timed ? tr(" ms") : tr(" 帧"));
    width->setValue(trigger.widthFrames > 0.0 ? trigger.widthFrames / framesPerUnit : (timed ? 1.0 : 10.0));
    auto *widthRow = new QHBoxLayout;
    widthRow->addWidget(widthCondition, 1);
    widthRow->addWidget(width, 1);
    // 脉宽框能不能填在下面 updateSlope 里一起管(开了斜率就不能填)
    auto *widthHint = new QLabel(tr("脉冲是两次穿过电平之间的那一段。边沿选上升沿看电平以上的正脉冲，在它结束(往下穿过)时触发；"
                                    "下降沿看负脉冲；都算就两种都看。抓偶尔出现的毛刺、过宽的脉冲用"),
                                 &dialog);
    widthHint->setProperty("role", "hint");
    widthHint->setWordWrap(true);
    HelpText::attach(widthHint);

    // 按斜率触发：从一个电平走到另一个电平用了多久(上升时间 / 下降时间)。另一个电平跟触发电平一高一低
    auto *slopeCondition = new QComboBox(&dialog);
    slopeCondition->setObjectName(QStringLiteral("triggerSlopeCondition"));
    slopeCondition->addItem(tr("不限"), int(EdgeTrigger::AnySlope));
    slopeCondition->addItem(tr("快于"), int(EdgeTrigger::Faster));
    slopeCondition->addItem(tr("慢于"), int(EdgeTrigger::Slower));
    slopeCondition->setCurrentIndex(qMax(0, slopeCondition->findData(int(trigger.slopeCondition))));
    auto *slopeTime = new QDoubleSpinBox(&dialog);
    slopeTime->setObjectName(QStringLiteral("triggerSlopeTime"));
    slopeTime->setRange(timed ? 0.001 : 0.1, 1e9);
    slopeTime->setDecimals(timed ? 3 : 1);
    slopeTime->setSuffix(timed ? tr(" ms") : tr(" 帧"));
    slopeTime->setValue(trigger.slopeFrames > 0.0 ? trigger.slopeFrames / framesPerUnit : (timed ? 1.0 : 10.0));
    auto *slopeLevel = new QDoubleSpinBox(&dialog);
    slopeLevel->setObjectName(QStringLiteral("triggerSlopeLevel"));
    slopeLevel->setRange(-1e12, 1e12);
    slopeLevel->setDecimals(6);
    slopeLevel->setPrefix(tr("另一个电平 "));
    slopeLevel->setValue(trigger.slopeCondition != EdgeTrigger::AnySlope ? trigger.slopeLevel : trigger.level);
    auto *slopeRow = new QHBoxLayout;
    slopeRow->addWidget(slopeCondition);
    slopeRow->addWidget(slopeTime, 1);
    slopeRow->addWidget(slopeLevel, 1);
    auto *slopeHint = new QLabel(tr("信号在触发电平和另一个电平之间走了多久：上升沿从低的那个电平往上走到高的那个，"
                                    "下降沿反过来，中途退回去重新算。抓边沿变慢(驱动能力不够)、变陡(干扰)用；开了斜率就不看脉宽和回差"),
                                 &dialog);
    slopeHint->setProperty("role", "hint");
    slopeHint->setWordWrap(true);
    HelpText::attach(slopeHint);
    auto updateSlope = [=] {
        const bool on = slopeCondition->currentData().toInt() != EdgeTrigger::AnySlope;
        slopeTime->setEnabled(on);
        slopeLevel->setEnabled(on);
        widthCondition->setEnabled(!on);  // 斜率和脉宽只能选一种
        width->setEnabled(!on && widthCondition->currentData().toInt() != EdgeTrigger::AnyWidth);
        hysteresis->setEnabled(!on);
    };
    QObject::connect(slopeCondition, &QComboBox::currentIndexChanged, &dialog, updateSlope);
    QObject::connect(widthCondition, &QComboBox::currentIndexChanged, &dialog, updateSlope);
    updateSlope();

    auto *mode = new QComboBox(&dialog);
    mode->addItem(tr("自动"), int(TimeWindow::Trigger::Auto));
    mode->addItem(tr("正常"), int(TimeWindow::Trigger::Normal));
    mode->addItem(tr("单次"), int(TimeWindow::Trigger::Single));
    mode->setToolTip(tr("自动：超时未触发时自动滚动\n正常：仅在触发时更新画面\n单次：触发后暂停，点击「继续」重新等待"));
    mode->setCurrentIndex(mode->findData(int(trigger.mode)));

    auto *position = new QDoubleSpinBox(&dialog);
    position->setRange(0.0, 100.0);
    position->setDecimals(0);
    position->setSingleStep(10.0);
    position->setSuffix(tr(" %"));
    position->setValue(trigger.position * 100.0);
    position->setToolTip(tr("触发点画在横轴的什么位置：0 % 最左(只看触发之后)，50 % 正中间，100 % 最右(只看触发之前)"));

    auto *autoExport = new QCheckBox(tr("单次触发后自动导出当前屏为 CSV"), &dialog);
    autoExport->setObjectName(QStringLiteral("triggerAutoExport"));
    autoExport->setChecked(trigger.autoExport);
    autoExport->setToolTip(tr("存在数据文件夹的 captures 里，文件名是触发的时间；终端里提示存到了哪"));
    auto updateMode = [=] { autoExport->setEnabled(mode->currentData().toInt() == TimeWindow::Trigger::Single); };
    QObject::connect(mode, &QComboBox::currentIndexChanged, &dialog, updateMode);
    updateMode();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("触发通道"), channel);
    form->addRow(tr("边沿"), edge);
    form->addRow(tr("触发电平"), levelRow);
    form->addRow(tr("回差"), hysteresis);
    form->addRow(QString(), hysteresisHint);
    form->addRow(tr("脉宽"), widthRow);
    form->addRow(QString(), widthHint);
    form->addRow(tr("斜率"), slopeRow);
    form->addRow(QString(), slopeHint);
    form->addRow(tr("模式"), mode);
    form->addRow(QString(), autoExport);
    form->addRow(tr("触发点位置"), position);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return false;

    trigger.enabled = true;
    trigger.channel = channel->currentData().toInt();
    trigger.edge = EdgeTrigger::Edge(edge->currentData().toInt());
    trigger.level = level->value();
    trigger.hysteresis = hysteresis->value();
    trigger.mode = TimeWindow::Trigger::Mode(mode->currentData().toInt());
    trigger.position = position->value() / 100.0;
    trigger.widthCondition = EdgeTrigger::WidthCondition(widthCondition->currentData().toInt());
    trigger.widthFrames = trigger.widthCondition == EdgeTrigger::AnyWidth ? 0.0 : width->value() * framesPerUnit;
    trigger.slopeCondition = EdgeTrigger::SlopeCondition(slopeCondition->currentData().toInt());
    trigger.slopeLevel = slopeLevel->value();
    trigger.slopeFrames = trigger.slopeCondition == EdgeTrigger::AnySlope ? 0.0 : slopeTime->value() * framesPerUnit;
    trigger.autoExport = autoExport->isChecked();
    window->setTrigger(trigger);
    return true;
}

} // namespace TriggerDialog

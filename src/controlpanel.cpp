#include "controlpanel.h"

#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

// 匿名命名空间：里面的函数只在这个 .cpp 里可见，相当于 C 里的 static 函数
namespace {

// 带说明的按钮：鼠标停在上面时显示 tip(固件 README 里对这条命令的说明)
QPushButton *makeButton(const QString &text, const QString &tip, QWidget *parent)
{
    auto *button = new QPushButton(text, parent);
    button->setToolTip(tip);
    return button;
}

// 一行"数值框 + 发送按钮"，用于 SET_SPEED 这类带参数的命令
QWidget *makeValueRow(double min, double max, double value, double step,
                      int decimals, const QString &suffix, QWidget *parent)
{
    auto *row = new QWidget(parent);

    auto *spin = new QDoubleSpinBox(row);
    spin->setRange(min, max);
    spin->setDecimals(decimals);
    spin->setSingleStep(step);
    spin->setValue(value);
    spin->setSuffix(suffix);

    auto *send = new QPushButton(QObject::tr("发送"), row);

    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(spin, 1);  // 1 = 拉伸系数，多出来的宽度都给数值框
    layout->addWidget(send);
    return row;
}

} // namespace

ControlPanel::ControlPanel(QWidget *parent)
    : QWidget(parent)
{
    // 停止按钮放在最上面、做得最显眼，任何页面下都能一下点到
    auto *stopButton = new QPushButton(tr("停止  STOP"), this);
    stopButton->setMinimumHeight(44);
    stopButton->setToolTip(tr("停机，同时中止正在进行的 LDQ / COGCAL / FLUXID / ENCSPIN。\n"
                              "停机时三相短接刹车，手转有阻力"));
    stopButton->setStyleSheet(QStringLiteral(
        "QPushButton { background: #c62828; color: white; font-weight: bold;"
        "              font-size: 15px; border-radius: 6px; }"
        "QPushButton:pressed { background: #8e0000; }"));

    auto *tabs = new QTabWidget(this);
    tabs->addTab(createRunPage(), tr("运行"));
    tabs->addTab(createCalibrationPage(), tr("辨识"));
    tabs->addTab(createSensoredPage(), tr("有感"));
    tabs->addTab(createDiagnosticPage(), tr("诊断"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(stopButton);
    layout->addWidget(tabs);
}

QWidget *ControlPanel::createRunPage()
{
    auto *page = new QWidget(this);

    // 无感：推荐流程 STOP -> SENSORLESS -> SMO/NLFO -> SET_SPEED
    auto *sensorless = new QGroupBox(tr("无感"), page);
    auto *grid = new QGridLayout(sensorless);
    grid->addWidget(makeButton(tr("参数辨识 SENSORLESS"),
                               tr("辨识 Rs/Ls 并回填 NLFO，完成后进入无感状态，再选观测器起转"),
                               sensorless), 0, 0, 1, 2);  // 第 0 行第 0 列，占 1 行 2 列
    grid->addWidget(makeButton(tr("SMO"), tr("强拖 → SMO 速度电流闭环，先做参数辨识"), sensorless), 1, 0);
    grid->addWidget(makeButton(tr("NLFO"), tr("强拖 → NLFO 磁链观测闭环，先做参数辨识"), sensorless), 1, 1);
    grid->addWidget(makeButton(tr("HFI"), tr("HFI 电流闭环(内含位置环)，零速、低速可用"), sensorless), 2, 0);
    grid->addWidget(makeButton(tr("HFISMO"), tr("HFI + SMO 按转速自动切换"), sensorless), 2, 1);
    grid->addWidget(makeButton(tr("开环强拖 STROG"), tr("不闭环，调试用"), sensorless), 3, 0, 1, 2);

    auto *sensored = new QGroupBox(tr("有感"), page);
    auto *sensoredLayout = new QVBoxLayout(sensored);
    sensoredLayout->addWidget(makeButton(tr("有感标定 SENSORUSE"),
                                         tr("检查磁编码器在不在位，再做电角度零点标定\n"
                                            "(转子会被拉到 0° 停约 1 秒)"),
                                         sensored));

    // 目标值：表单布局，左边标签右边输入
    auto *targets = new QGroupBox(tr("目标值"), page);
    auto *form = new QFormLayout(targets);
    form->addRow(tr("转速"), makeValueRow(-10000, 10000, 1000, 100, 0, tr(" rpm"), targets));
    form->addRow(tr("位置"), makeValueRow(-1e6, 1e6, 0, 90, 1, tr(" °"), targets));
    form->addRow(tr("电流限制"), makeValueRow(0, 50, 2, 0.1, 2, tr(" A"), targets));

    auto *layout = new QVBoxLayout(page);
    layout->addWidget(sensorless);
    layout->addWidget(sensored);
    layout->addWidget(targets);
    layout->addStretch();  // 弹簧：把上面的控件顶到页面顶部
    return page;
}

QWidget *ControlPanel::createCalibrationPage()
{
    auto *page = new QWidget(this);

    auto *motor = new QGroupBox(tr("电机参数"), page);
    auto *motorLayout = new QVBoxLayout(motor);
    motorLayout->addWidget(makeButton(tr("Ld / Lq 辨识  LDQ"),
                                      tr("约 1.5 秒，只能停机时发，只报不回填"), motor));
    motorLayout->addWidget(makeButton(tr("磁链辨识  FLUXID"),
                                      tr("约 1 秒，电机要在稳速转，并且跑过参数辨识"), motor));

    auto *cogging = new QGroupBox(tr("齿槽标定"), page);
    auto *coggingLayout = new QVBoxLayout(cogging);
    coggingLayout->addWidget(makeButton(tr("完整标定  COGCAL"),
                                        tr("电机慢转一圈再转回，约 4 分钟。只发一次然后等"), cogging));
    coggingLayout->addWidget(makeButton(tr("快速标定  COGCAL FAST"),
                                        tr("只转一圈，约 2 分钟，表粗一些"), cogging));

    auto *layout = new QVBoxLayout(page);
    layout->addWidget(motor);
    layout->addWidget(cogging);
    layout->addStretch();
    return page;
}

QWidget *ControlPanel::createSensoredPage()
{
    auto *page = new QWidget(this);

    auto *detent = new QGroupBox(tr("旋钮档位"), page);
    auto *detentForm = new QFormLayout(detent);
    detentForm->addRow(tr("格距"), makeValueRow(0, 360, 60, 5, 1, tr(" °"), detent));
    detentForm->addRow(makeButton(tr("退出档位  DETENT_OFF"),
                                  tr("停在最后一格，仍留在位置环"), detent));

    auto *flywheel = new QGroupBox(tr("虚拟飞轮"), page);
    auto *flywheelForm = new QFormLayout(flywheel);
    auto *flywheelButtons = new QHBoxLayout;
    flywheelButtons->addWidget(makeButton(tr("开启"), tr("手拧有粘滞阻力，松手慢慢滑停"), flywheel));
    flywheelButtons->addWidget(makeButton(tr("关闭"), tr("电流指令清零，轴完全自由"), flywheel));
    flywheelForm->addRow(flywheelButtons);
    flywheelForm->addRow(tr("阻力"), makeValueRow(0, 5, 0.8, 0.1, 2, tr(" A"), flywheel));
    flywheelForm->addRow(tr("滑行"), makeValueRow(0, 10, 1, 0.1, 2, tr(" s"), flywheel));

    auto *compensation = new QGroupBox(tr("补偿"), page);
    auto *compensationForm = new QFormLayout(compensation);
    compensationForm->addRow(tr("齿槽增益"), makeValueRow(0, 2, 1, 0.1, 2, QString(), compensation));
    compensationForm->addRow(tr("dq 前馈"), makeValueRow(0, 2, 1, 0.1, 2, QString(), compensation));

    auto *layout = new QVBoxLayout(page);
    layout->addWidget(detent);
    layout->addWidget(flywheel);
    layout->addWidget(compensation);
    layout->addStretch();
    return page;
}

QWidget *ControlPanel::createDiagnosticPage()
{
    auto *page = new QWidget(this);

    auto *encoder = new QGroupBox(tr("编码器"), page);
    auto *encoderLayout = new QVBoxLayout(encoder);
    encoderLayout->addWidget(makeButton(tr("在位检测  ENCTEST"),
                                        tr("重测磁编码器在不在位，电机静止时测最准"), encoder));
    encoderLayout->addWidget(makeButton(tr("耦合验证  ENCSPIN"),
                                        tr("开环强拖正反各一次(约 4 秒)，看编码器跟不跟转"), encoder));
    auto *warning = new QLabel(tr("⚠️ ENCSPIN 电机会真的转，轴上别挂东西"), encoder);
    warning->setWordWrap(true);
    encoderLayout->addWidget(warning);

    auto *layout = new QVBoxLayout(page);
    layout->addWidget(encoder);
    layout->addStretch();
    return page;
}

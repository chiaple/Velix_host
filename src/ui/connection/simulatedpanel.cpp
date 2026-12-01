#include "ui/connection/simulatedpanel.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QJsonObject>
#include <QLabel>
#include <QVBoxLayout>

#include "comm/simulatedsource.h"
#include "ui/helptext.h"

SimulatedPanel::SimulatedPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_simulated(new SimulatedSource(this))
    , m_array(new QCheckBox(tr("附带 6×8 温度阵列(多 48 路，给阵列图用)"), this))
{
    auto *note = new QLabel(tr("不接硬件，生成 7 路演示波形、3 路姿态（横滚 / 俯仰 / 航向）、三相电流、\n"
                               "状态(停机 / 运行 / 警告 / 故障)、风矢量和几行文字；发 f / e 会像 Bootloader 一样收文件"),
                            this);
    note->setProperty("role", "note");
    HelpText::attach(note);
    m_array->setToolTip(tr("一行一行排的 48 路温度 T1-1 ~ T6-8，从 CH16 开始；故障时右上角会多一块很烫的地方。下次连接时生效"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(note);
    layout->addWidget(m_array);
    m_image = new QCheckBox(tr("附带实时图像(20 FPS，编号 0，动态剪影 / 轮廓曲线演示)"), this);
    layout->addWidget(m_image);
    m_frequencyResponse = new QCheckBox(tr("频响测试（前两路：噪声输入、一阶低通输出）"), this);
    m_frequencyResponse->setToolTip(tr("下次连接生效。CH0 为宽频噪声；CH1 = 0.1·CH0 + 0.9·上一输出。实测伯德图可与 z 域 b=[0.1]、a=[1,-0.9]、Fs=1000 Hz 比较。"));
    layout->addWidget(m_frequencyResponse);
    m_performance = new QCheckBox(tr("性能测试（替换演示数据，下次连接生效）"), this);
    layout->addWidget(m_performance);
    auto *fields = new QWidget(this);
    auto *form = new QFormLayout(fields);
    form->setContentsMargins(0, 0, 0, 0);
    m_performanceRate = new QSpinBox(fields);
    m_performanceRate->setRange(100, 20000);
    m_performanceRate->setValue(5000);
    m_performanceRate->setSuffix(tr(" 帧/秒"));
    m_performanceChannels = new QSpinBox(fields);
    m_performanceChannels->setRange(1, 64);
    m_performanceChannels->setValue(8);
    form->addRow(tr("采样率"), m_performanceRate);
    form->addRow(tr("通道数"), m_performanceChannels);
    layout->addWidget(fields);
    auto *stressNote = new QLabel(tr("每四路依次为阶跃、尖峰、量程切换、密集跳变；量程每 2 秒切换，8 秒循环。\n"
                                       "建议先用 5000 帧/秒、8 通道，逐步增加负载；示波器可开启帧率显示观察。"), this);
    stressNote->setProperty("role", "note");
    stressNote->setWordWrap(true);
    HelpText::attach(stressNote);
    layout->addWidget(stressNote);
    fields->setEnabled(false);
    connect(m_performance, &QCheckBox::toggled, this, [this, fields](bool enabled) {
        fields->setEnabled(enabled);
        for (auto *option : {m_array, m_image, m_frequencyResponse}) option->setEnabled(!enabled);
    });
}

QJsonObject SimulatedPanel::saveSettings() const
{
    return {{"array", m_array->isChecked()}, {"image", m_image->isChecked()}, {"frequencyResponse", m_frequencyResponse->isChecked()},
            {"performance", m_performance->isChecked()}, {"performanceRate", m_performanceRate->value()},
            {"performanceChannels", m_performanceChannels->value()}};
}

void SimulatedPanel::loadSettings(const QJsonObject &settings)
{
    m_performance->setChecked(settings.value("performance").toBool(false));
    m_performanceRate->setValue(settings.value("performanceRate").toInt(5000));
    m_performanceChannels->setValue(settings.value("performanceChannels").toInt(8));
    m_array->setChecked(settings.value("array").toBool(false));
    m_image->setChecked(settings.value("image").toBool(false));
    m_frequencyResponse->setChecked(settings.value("frequencyResponse").toBool(false));
}

DataSource *SimulatedPanel::source() const
{
    return m_simulated;
}

bool SimulatedPanel::open(QString *)
{
    m_simulated->setArrayEnabled(m_array->isChecked());
    m_simulated->setImageEnabled(m_image->isChecked());
    m_simulated->setFrequencyResponseEnabled(m_frequencyResponse->isChecked());
    m_simulated->setPerformanceTest(m_performance->isChecked(), m_performanceRate->value(), m_performanceChannels->value());
    m_simulated->open();
    return true;
}

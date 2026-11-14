#include "ui/connection/simulatedpanel.h"

#include <QCheckBox>
#include <QJsonObject>
#include <QLabel>
#include <QVBoxLayout>

#include "comm/simulatedsource.h"

SimulatedPanel::SimulatedPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_simulated(new SimulatedSource(this))
    , m_array(new QCheckBox(tr("附带 6×8 温度阵列(多 48 路，给阵列图用)"), this))
{
    auto *note = new QLabel(tr("不接硬件，生成 7 路演示波形、3 路姿态（横滚 / 俯仰 / 航向）、三相电流、\n"
                               "状态(停机 / 运行 / 警告 / 故障)、风矢量和几行文字；发 f / e 会像 Bootloader 一样收文件"),
                            this);
    note->setProperty("role", "note");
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
}

QJsonObject SimulatedPanel::saveSettings() const
{
    return {{"array", m_array->isChecked()}, {"image", m_image->isChecked()}, {"frequencyResponse", m_frequencyResponse->isChecked()}};
}

void SimulatedPanel::loadSettings(const QJsonObject &settings)
{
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
    m_simulated->open();
    return true;
}

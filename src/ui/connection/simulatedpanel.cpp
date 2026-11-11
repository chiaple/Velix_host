#include "ui/connection/simulatedpanel.h"

#include <QHBoxLayout>
#include <QLabel>

#include "comm/simulatedsource.h"

SimulatedPanel::SimulatedPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_simulated(new SimulatedSource(this))
{
    auto *note = new QLabel(tr("不接硬件，生成 7 路演示波形、3 路姿态（横滚 / 俯仰 / 航向）、三相电流和几行文字；\n发 f / e 会像 Bootloader 一样收文件"), this);
    note->setProperty("role", "note");
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(note);
    layout->addStretch();
}

DataSource *SimulatedPanel::source() const
{
    return m_simulated;
}

bool SimulatedPanel::open(QString *)
{
    m_simulated->open();
    return true;
}

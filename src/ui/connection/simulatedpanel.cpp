#include "ui/connection/simulatedpanel.h"

#include <QHBoxLayout>
#include <QLabel>

#include "comm/simulatedsource.h"

SimulatedPanel::SimulatedPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_simulated(new SimulatedSource(this))
{
    auto *note = new QLabel(tr("不接硬件，生成 7 路演示波形和几行文字；发 f / e 会像 Bootloader 一样收文件"), this);
    // 窗口窄的时候顶部栏先压缩这段说明：最小宽度设小，放不下的部分被截掉，鼠标停上去看全文
    note->setMinimumWidth(60);
    note->setToolTip(note->text());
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

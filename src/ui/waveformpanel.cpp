#include "ui/waveformpanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/waveformview.h"

WaveformPanel::WaveformPanel(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
    , m_view(new WaveformView(store, this))
{
    auto *title = new QLabel(tr("波形"), this);
    title->setProperty("role", "sectionTitle");

    // 显示最近多少帧。数据中心默认存 20 万帧，最大就到这里
    auto *windowBox = new QComboBox(this);
    for (int frames : {1000, 5000, 20000, 100000, 200000})
        windowBox->addItem(tr("%L1 点").arg(frames), frames);  // %L1：按本地习惯加千分位
    windowBox->setCurrentIndex(1);
    connect(windowBox, &QComboBox::currentIndexChanged, this, [this, windowBox] {
        m_view->setWindowSize(windowBox->currentData().toLongLong());
    });
    m_view->setWindowSize(windowBox->currentData().toLongLong());

    auto *pause = new QPushButton(tr("暂停"), this);
    pause->setCheckable(true);  // 按一下按下去，再按一下弹起来
    connect(pause, &QPushButton::toggled, this, [this, pause](bool paused) {
        m_view->setPaused(paused);
        pause->setText(paused ? tr("继续") : tr("暂停"));
    });

    auto *clear = new QPushButton(tr("清空"), this);
    connect(clear, &QPushButton::clicked, store, &ChannelStore::clear);

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addStretch();
    header->addWidget(new QLabel(tr("显示"), this));
    header->addWidget(windowBox);
    header->addWidget(pause);
    header->addWidget(clear);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addWidget(m_view, 1);
}

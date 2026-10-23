#include "ui/workspace.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSplitter>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/waveformtile.h"
#include "ui/waveformview.h"

namespace {

constexpr int kGridColumns = 2;
constexpr int kSpacing = 10;

} // namespace

Workspace::Workspace(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(new TimeWindow(store, this))
    , m_layout(new QVBoxLayout(this))
    , m_emptyHint(new QLabel(tr("工作台是空的\n点上面的「＋ 波形」添加一个波形图"), this))
{
    auto *title = new QLabel(tr("工作台"), this);
    title->setProperty("role", "sectionTitle");

    auto *addButton = new QPushButton(tr("＋ 波形"), this);
    connect(addButton, &QPushButton::clicked, this, [this] { addWaveform(); });

    auto *arrangementBox = new QComboBox(this);
    arrangementBox->addItem(tr("上下排列"), int(Arrangement::Stack));
    arrangementBox->addItem(tr("两列网格"), int(Arrangement::Grid));
    connect(arrangementBox, &QComboBox::currentIndexChanged, this, [this, arrangementBox] {
        m_arrangement = Arrangement(arrangementBox->currentData().toInt());
        relayout();
    });

    // 显示最近多少帧。数据中心默认存 20 万帧，最大就到这里
    auto *windowBox = new QComboBox(this);
    for (int frames : {1000, 5000, 20000, 100000, 200000})
        windowBox->addItem(tr("%L1 点").arg(frames), frames);  // %L1：按本地习惯加千分位
    windowBox->setCurrentIndex(1);
    m_window->setSize(windowBox->currentData().toLongLong());
    connect(windowBox, &QComboBox::currentIndexChanged, this, [this, windowBox] {
        m_window->setSize(windowBox->currentData().toLongLong());
    });

    auto *pause = new QPushButton(tr("暂停"), this);
    pause->setCheckable(true);  // 按一下按下去，再按一下弹起来
    connect(pause, &QPushButton::toggled, this, [this, pause](bool paused) {
        m_window->setPaused(paused);
        pause->setText(paused ? tr("继续") : tr("暂停"));
    });

    auto *clear = new QPushButton(tr("清空"), this);
    connect(clear, &QPushButton::clicked, store, &ChannelStore::clear);

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addSpacing(8);
    header->addWidget(addButton);
    header->addWidget(arrangementBox);
    header->addStretch();
    header->addWidget(new QLabel(tr("显示"), this));
    header->addWidget(windowBox);
    header->addWidget(pause);
    header->addWidget(clear);

    m_emptyHint->setProperty("role", "hint");
    m_emptyHint->setAlignment(Qt::AlignCenter);

    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(8);
    m_layout->addLayout(header);
    m_layout->addWidget(m_emptyHint, 1);

    addWaveform(true);  // 默认放一个显示全部通道的波形图
}

void Workspace::addWaveform(bool showAllChannels)
{
    auto *tile = new WaveformTile(tr("波形 %1").arg(m_nextNumber++), m_store, m_window, this);
    tile->view()->setShowAllChannels(showAllChannels);
    connect(tile, &Tile::closeRequested, this, &Workspace::removeTile);

    m_tiles.append(tile);
    relayout();
}

void Workspace::removeTile(Tile *tile)
{
    m_tiles.removeOne(tile);

    // 这个函数是从控件自己的关闭按钮信号里调过来的，不能当场 delete 它
    // (按钮的处理函数还没返回)。deleteLater 等这一轮事件处理完再删，是 Qt 里删对象的安全做法
    tile->hide();
    tile->setParent(this);  // 先挪出容器，免得下面 relayout 删容器时把它一起删了
    tile->deleteLater();

    relayout();
}

// 按当前排列方式重新摆放所有控件：新建一个容器，把控件放进去，再删掉旧容器
void Workspace::relayout()
{
    // 先把控件从旧容器里拿出来，不然删旧容器时控件会跟着被删(父对象删除时会删掉所有子对象)
    for (Tile *tile : m_tiles)
        tile->setParent(this);
    delete m_container;
    m_container = nullptr;

    m_emptyHint->setVisible(m_tiles.isEmpty());
    if (m_tiles.isEmpty())
        return;

    if (m_arrangement == Arrangement::Stack) {
        auto *splitter = new QSplitter(Qt::Vertical, this);
        splitter->setHandleWidth(kSpacing);
        splitter->setChildrenCollapsible(false);
        for (Tile *tile : m_tiles)
            splitter->addWidget(tile);
        splitter->setSizes(QList<int>(m_tiles.size(), 1000));  // 每个图一样高
        m_container = splitter;
    } else {
        auto *grid = new QWidget(this);
        auto *gridLayout = new QGridLayout(grid);
        gridLayout->setContentsMargins(0, 0, 0, 0);
        gridLayout->setSpacing(kSpacing);
        for (int i = 0; i < m_tiles.size(); ++i) {
            // 个数是奇数时，最后一个占满一整行
            const bool lastAlone = (i == m_tiles.size() - 1) && (i % kGridColumns == 0);
            gridLayout->addWidget(m_tiles[i], i / kGridColumns, i % kGridColumns, 1, lastAlone ? kGridColumns : 1);
        }
        m_container = grid;
    }

    m_layout->addWidget(m_container, 1);
    for (Tile *tile : m_tiles)
        tile->show();  // 换父对象会让控件隐藏，要重新显示
}

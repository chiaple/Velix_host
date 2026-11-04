#include "ui/waveformtile.h"

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEnterEvent>
#include <QEvent>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QCursor>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSplitter>
#include <QPushButton>
#include <QToolButton>
#include <QHBoxLayout>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/plotstyle.h"
#include "ui/spectrumview.h"
#include "ui/waveformview.h"

namespace {

// 菜单里通道名前面的勾选框，用通道颜色画：勾上是实心色块加白色对勾，没勾是空心方框。
// Qt 的菜单项有图标时不画对勾，所以把勾选状态直接画进图标里
QIcon checkIcon(const QColor &color, bool checked, qreal devicePixelRatio)
{
    constexpr int kSize = 14;
    QPixmap pixmap(QSize(kSize, kSize) * devicePixelRatio);  // Retina 屏按 2 倍像素画，不会糊
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF box(1.5, 1.5, kSize - 3, kSize - 3);
    if (checked) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(box, 3, 3);
        painter.setPen(QPen(Qt::white, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF({{4.0, 7.2}, {6.2, 9.4}, {10.2, 4.8}}));
    } else {
        painter.setPen(QPen(color, 1.4));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 3, 3);
    }
    return QIcon(pixmap);
}

} // namespace

WaveformTile::WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                           QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_meter(meter)
    , m_view(new WaveformView(store, window, this))
    , m_spectrum(new SpectrumView(store, window, meter, this))
    , m_splitter(new QSplitter(Qt::Vertical, this))
    , m_spectrumAction(new QAction(tr("频域(FFT)"), this))
    , m_smoothAction(new QAction(tr("纵轴平滑"), this))
    , m_cursorAction(new QAction(tr("测量游标 A / B"), this))
    , m_channelMenu(new QMenu(this))
{
    m_bindButton = new QPushButton(tr("选择通道"), this);
    m_bindButton->setObjectName(QStringLiteral("bindChannels"));
    connect(m_bindButton, &QPushButton::clicked, this, &WaveformTile::titleDoubleClicked);
    connect(m_view, &WaveformView::shownChannelsChanged, this, &WaveformTile::updateBindingButton);
    connect(store, &ChannelStore::channelsChanged, this, &WaveformTile::updateBindingButton);
    // 菜单每次打开前现做：通道数量和名称随时会变
    connect(m_channelMenu, &QMenu::aboutToShow, this, &WaveformTile::rebuildChannelMenu);

    // 菜单默认点一下就关，选多个通道要反复打开很烦。装一个事件过滤器，
    // 在菜单处理鼠标松开之前截住它，自己切换勾选状态，菜单就不关了
    m_channelMenu->installEventFilter(this);

    // 鼠标没按键移动时，波形图默认收不到 mouseMoveEvent；打开 mouseTracking 才收得到。
    // 用事件过滤器在这里看一眼鼠标位置，决定名字要不要露出来(见 eventFilter)
    m_view->setMouseTracking(true);
    m_view->installEventFilter(this);

    m_channelMenu->setTitle(tr("通道"));

    // 频谱画哪些通道跟波形图一样：把"去问波形图"这件事写成 lambda 交给频谱图，
    // 频谱图不用知道波形图是谁，也不用另外记一份通道选择
    m_spectrum->setChannelFilter([this](int index) { return m_view->isChannelShown(index); });

    // QAction：菜单里的"一项"。设成可勾选，点一下勾上、再点一下取消，跟原来按下 / 弹起的开关按钮一样
    m_spectrumAction->setCheckable(true);
    connect(m_spectrumAction, &QAction::toggled, this, &WaveformTile::setSpectrumShown);

    // 「纵轴平滑」：默认勾上，纵轴的范围变了时滑过去；取消勾选就跟以前一样一下跳过去。波形和频谱一起开关
    m_smoothAction->setCheckable(true);
    m_smoothAction->setChecked(true);
    m_smoothAction->setToolTip(tr("自动纵轴的范围变了时，在零点几秒里滑过去，不一下跳过去"));
    connect(m_smoothAction, &QAction::toggled, this, [this](bool on) {
        m_view->setYSmoothing(on);
        m_spectrum->setYSmoothing(on);
    });

    // 「测量游标」：游标记在共用的 TimeWindow 里，所有波形图共用一对。
    // 在哪个图上打开 / 关掉，别的图的勾选也跟着变：TimeWindow 一变就把勾同步过来。
    // QSignalBlocker 在同步时暂时不让 toggled 发出去，免得"同步勾选 → toggled → 又去设 TimeWindow"绕圈
    m_cursorAction->setCheckable(true);
    m_cursorAction->setToolTip(tr("两条竖线量两处的值和差。拖动竖线移动，点一下波形图后 ← / → 一次挪一帧"));
    connect(m_cursorAction, &QAction::toggled, window, &TimeWindow::setCursorsShown);
    connect(window, &TimeWindow::changed, this, [this, window] {
        const QSignalBlocker blocker(m_cursorAction);
        m_cursorAction->setChecked(window->cursorsShown());
    });
    m_cursorAction->setChecked(window->cursorsShown());
    m_quickBar = new QWidget(this);
    m_quickBar->setObjectName(QStringLiteral("waveformTools"));
    auto *tools = new QHBoxLayout(m_quickBar);
    tools->setContentsMargins(2, 2, 2, 2);
    tools->setSpacing(2);
    auto *channels = new QToolButton(m_quickBar);
    channels->setText(tr("通道"));
    channels->setToolTip(tr("选择此波形显示的通道"));
    connect(channels, &QToolButton::clicked, this, &WaveformTile::titleDoubleClicked);
    auto *cursors = new QToolButton(m_quickBar);
    cursors->setText(tr("游标"));
    cursors->setCheckable(true);
    cursors->setChecked(m_cursorAction->isChecked());
    cursors->setToolTip(m_cursorAction->toolTip());
    connect(cursors, &QToolButton::toggled, m_cursorAction, &QAction::setChecked);
    connect(m_cursorAction, &QAction::changed, cursors, [this, cursors] {
        const QSignalBlocker blocker(cursors);
        cursors->setChecked(m_cursorAction->isChecked());
    });
    connect(window, &TimeWindow::changed, cursors, [window, cursors] {
        const QSignalBlocker blocker(cursors);
        cursors->setChecked(window->cursorsShown());
    });
    auto *automatic = new QToolButton(m_quickBar);
    automatic->setText(tr("自动缩放"));
    automatic->setToolTip(tr("恢复纵轴自动缩放，保留当前时间范围"));
    connect(automatic, &QToolButton::clicked, m_view, &WaveformView::setAutoY);
    for (auto *button : {channels, cursors, automatic}) tools->addWidget(button);
    m_quickBar->hide();

    // 左上角的标签显示正在画的通道：选的通道变了、通道名字或数量变了，都重新取一次
    connect(m_view, &WaveformView::shownChannelsChanged, this, [this] { refreshTitle(); });
    connect(m_store, &ChannelStore::channelsChanged, this, [this] { refreshTitle(); });
    setTitleToolTip(tr("这个图画的通道。按住拖动，双击选通道，右键看更多操作"));
    refreshTitle();

    // QSplitter：几块控件排在一起，中间夹着可以拖的分隔条，拖它改各块的大小
    m_splitter->addWidget(m_view);
    m_splitter->addWidget(m_spectrum);
    m_splitter->setChildrenCollapsible(false);  // 拖到头也不会把某一块完全压没
    m_spectrum->hide();
    connect(m_splitter, &QSplitter::splitterMoved, this, [this] {
        const QList<int> sizes = m_splitter->sizes();
        if (sizes.size() == 2 && sizes[0] + sizes[1] > 0)
            m_spectrumShare = double(sizes[1]) / (sizes[0] + sizes[1]);
    });

    enableSettings();
    setContent(m_splitter);
    titleSizeChanged(titleSize());  // 基类构造时调不到这个子类版本，这里补一次
    updateBindingButton();
}

void WaveformTile::updateBindingButton()
{
    if (!m_bindButton)
        return;
    // 只在手动选通道、又一个都没选时出来。"显示全部通道"时还没数据也不出来：数据一来全部通道自动显示，
    // 不用选(不然会挡住中间「等待数据…」的提示)
    m_bindButton->setVisible(!m_view->showsAllChannels() && m_view->visibleChannels().isEmpty());
    m_bindButton->adjustSize();
    m_bindButton->move((width() - m_bindButton->width()) / 2, (height() - m_bindButton->height()) / 2);
    m_bindButton->raise();
    if (m_quickBar) {
        m_quickBar->adjustSize();
        // 顶部预留设置/关闭的位置，避开底部横轴刻度和上方读数表。
        m_quickBar->move(qMax(8, width() - m_quickBar->width() - 84), 4);
        m_quickBar->raise();
    }
}

void WaveformTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    updateBindingButton();
}

QSize WaveformTile::minimumGridSize() const
{
    return m_spectrumAction->isChecked() ? QSize(60, 50) : QSize(60, 30);
}

void WaveformTile::setSpectrumShown(bool shown)
{
    m_spectrum->setVisible(shown);
    if (shown) {
        // setSizes 的数字只看比例：分隔条按 1000 份里各占多少分，Qt 会换算成实际像素
        const int spectrum = qRound(1000 * m_spectrumShare);
        m_splitter->setSizes({1000 - spectrum, spectrum});
    }
    emit minimumGridSizeChanged();  // 打开频谱要 250 像素高，太矮的话页面会把它往下拉高
}

// 设置对话框：频谱的采样率和纵轴刻度
void WaveformTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("波形设置"));

    auto *rate = new QDoubleSpinBox(&dialog);
    rate->setRange(0.0, 100e6);
    rate->setDecimals(2);
    rate->setSuffix(tr(" Hz"));
    // specialValueText：数值等于最小值(这里是 0)时不显示数字，显示这段文字，正好用来表示"自动"
    rate->setSpecialValueText(tr("自动(设了 Δt 用 1/Δt，否则用实测帧率)"));
    rate->setValue(m_spectrum->manualSampleRate());
    rate->setMinimumWidth(220);

    const double measured = m_meter->rate();
    auto *rateHint = new QLabel(tr("每秒发多少帧。比如每 0.8 ms 发一帧就是 1250 Hz\n%1")
                                    .arg(measured > 0.0 ? tr("现在实测 %L1 帧/秒").arg(measured, 0, 'f', 1)
                                                        : tr("现在还没有数据，测不出帧率")),
                                &dialog);
    rateHint->setProperty("role", "hint");

    auto *scale = new QComboBox(&dialog);
    scale->addItem(tr("线性(跟原数据同单位)"), false);
    scale->addItem(tr("dB(小的谐波也看得见)"), true);
    scale->setCurrentIndex(m_spectrum->isDecibel() ? 1 : 0);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("频谱采样率"), rate);
    form->addRow(QString(), rateHint);
    form->addRow(tr("频谱纵轴"), scale);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_spectrum->setManualSampleRate(rate->value());
    m_spectrum->setDecibel(scale->currentData().toBool());
}

void WaveformTile::rebuildChannelMenu()
{
    m_channelMenu->clear();

    m_channelMenu->addAction(tr("显示全部"), this, [this] { m_view->setShowAllChannels(true); });
    m_channelMenu->addAction(tr("全部不显示"), this, [this] {
        m_view->setShowAllChannels(false);
    });

    if (m_store->count() == 0) {
        m_channelMenu->addSeparator();
        m_channelMenu->addAction(tr("还没有通道"))->setEnabled(false);
        return;
    }

    m_channelMenu->addSeparator();
    const qreal dpr = devicePixelRatioF();
    auto addChannel = [this, dpr](int i) {
        const ChannelStore::Channel &channel = m_store->channel(i);
        const bool shown = m_view->isChannelShown(i);
        QAction *action = m_channelMenu->addAction(checkIcon(channel.color, shown, dpr), channel.name);
        action->setCheckable(true);
        action->setChecked(shown);

        const QColor color = channel.color;
        connect(action, &QAction::toggled, this, [this, i, action, color, dpr](bool checked) {
            m_view->setChannelShown(i, checked);
            action->setIcon(checkIcon(color, checked, dpr));  // 菜单不关，图标要跟着变
        });
    };
    // 跟侧边栏通道列表一样：先实际通道，再分隔开列 function(虚拟通道)
    for (int k = 0; k < m_store->actualChannelCount(); ++k)
        addChannel(m_store->actualChannelIndex(k));
    bool sectionAdded = false;
    for (int i = 0; i < m_store->count(); ++i) {
        if (!m_store->channel(i).virtualChannel)
            continue;
        if (!sectionAdded) {
            m_channelMenu->addSection(tr("function"));
            sectionAdded = true;
        }
        addChannel(i);
    }
}

// 保存：{"showAll": false, "channels": [0, 1, 2], "yAuto": false, "yMin": -2.5, "yMax": 2.5, "ySmooth": true,
//        "spectrum": {"shown": true, "share": 0.45, "sampleRate": 0, "db": false}}
QJsonObject WaveformTile::saveSettings() const
{
    QJsonArray channels;
    for (int index : m_view->shownChannels())
        channels.append(index);

    QJsonObject settings{{"showAll", m_view->showsAllChannels()},
                         {"channels", channels},
                         {"yAuto", m_view->isAutoY()},
                         {"ySmooth", m_smoothAction->isChecked()}};
    if (!m_view->isAutoY()) {
        settings.insert("yMin", m_view->yMin());
        settings.insert("yMax", m_view->yMax());
    }
    settings.insert("spectrum", QJsonObject{
                                    {"shown", m_spectrumAction->isChecked()},
                                    {"share", m_spectrumShare},
                                    {"sampleRate", m_spectrum->manualSampleRate()},
                                    {"db", m_spectrum->isDecibel()},
                                });
    return settings;
}

void WaveformTile::loadSettings(const QJsonObject &settings)
{
    m_view->setShowAllChannels(settings.value("showAll").toBool());
    const QJsonArray channels = settings.value("channels").toArray();
    for (const QJsonValue &value : channels)
        m_view->setChannelShown(value.toInt(), true);

    // 老版本存的布局没有 yAuto，默认就是自适应
    if (!settings.value("yAuto").toBool(true))
        m_view->setManualYRange(settings.value("yMin").toDouble(), settings.value("yMax").toDouble());

    // 老版本存的布局没有 ySmooth：默认平滑
    m_smoothAction->setChecked(settings.value("ySmooth").toBool(true));  // 会发 toggled，波形和频谱一起设

    // 老版本存的布局没有 spectrum：不显示频谱，采样率自动
    const QJsonObject spectrum = settings.value("spectrum").toObject();
    m_spectrumShare = qBound(0.15, spectrum.value("share").toDouble(m_spectrumShare), 0.85);
    m_spectrum->setManualSampleRate(spectrum.value("sampleRate").toDouble());
    m_spectrum->setDecibel(spectrum.value("db").toBool());
    m_spectrumAction->setChecked(spectrum.value("shown").toBool());  // 会发 toggled，显示出来
}

// 事件过滤器：被"过滤"的对象(这里是菜单)收到的每个事件，都先交给这个函数看一眼。
// 返回 true 表示"我处理了，不用再给菜单"，返回 false 表示照常交给菜单
// 右键菜单上半截：「通道」子菜单、「频域」「纵轴平滑」「测量游标」三个开关。下面的「设置… / 改名… / 关闭」由基类 Tile 接上
void WaveformTile::fillContextMenu(QMenu *menu)
{
    menu->addMenu(m_channelMenu);  // 通道菜单还是原来那个，勾选时不关菜单的事件过滤器照样起作用
    menu->addAction(m_spectrumAction);
    menu->addAction(m_smoothAction);
    menu->addAction(m_cursorAction);
}

QPoint WaveformTile::titlePosition(const QSize &) const
{
    // 内容区从 (8, 8) 开始，波形图在内容区最上面；绘图区再往里缩进坐标轴留白。跟「纵轴手动」提示对齐
    return {8 + PlotStyle::kMarginLeft + 6, 8 + PlotStyle::kMarginTop + 6};
}

QString WaveformTile::titleText() const
{
    const QList<int> channels = m_view->visibleChannels();
    if (channels.isEmpty())
        return tr("待绑定");

    // 每个通道：通道颜色的小方块 + 名字。最多列 4 个，再多标签太长，压住波形
    constexpr int kMaxListed = 4;
    QStringList parts;
    for (int i = 0; i < channels.size() && i < kMaxListed; ++i) {
        const int index = channels[i];
        if (index >= m_store->count()) {  // 选了但还没收到这个通道的数据
            parts << QStringLiteral("CH%1").arg(index);
            continue;
        }
        const ChannelStore::Channel &channel = m_store->channel(index);
        parts << QStringLiteral("<span style=\"color:%1\">■</span>&nbsp;%2")
                     .arg(channel.color.name(), channel.name.toHtmlEscaped());  // 名字里有 < & 要转义，不然被当成 HTML
    }
    QString text = parts.join(QStringLiteral("&nbsp;&nbsp;&nbsp;"));
    if (channels.size() > kMaxListed)
        text += tr("&nbsp;&nbsp;…共 %1 个").arg(channels.size());
    return text;
}

void WaveformTile::titleDoubleClicked()
{
    m_channelMenu->exec(QCursor::pos());  // 在鼠标那里弹出「通道」菜单，勾选画哪些通道
}

void WaveformTile::titleSizeChanged(const QSize &size)
{
    m_view->setTitleReserve(size.width() + 6);
}

// enterEvent / leaveEvent：鼠标进出这个控件时 Qt 自动调用的虚函数，有点像 EXTI 的上升沿 / 下降沿中断。
// 鼠标不在控件上：名字和帧率都显示，扫一眼知道是哪个图、刷得怎么样；
// 鼠标移上来：说明要细看波形了，名字和帧率都藏起来(暂停、纵轴手动这些状态提示不藏)
void WaveformTile::enterEvent(QEnterEvent *event)
{
    m_quickBar->show();
    updateBindingButton();
    m_view->setInfoVisible(false);
    m_spectrum->setInfoVisible(false);
    Tile::enterEvent(event);
    setTitleSuppressed(!titleHotZone().contains(event->position().toPoint()));
}

void WaveformTile::leaveEvent(QEvent *event)
{
    m_quickBar->hide();
    m_view->setInfoVisible(true);
    m_spectrum->setInfoVisible(true);
    setTitleSuppressed(false);
    Tile::leaveEvent(event);
}

// 名字原来在的地方再往外扩一点：鼠标移到这里名字重新出来，才能按住它拖动
QRect WaveformTile::titleHotZone() const
{
    return QRect(titlePosition(titleSize()), titleSize()).adjusted(-6, -6, 6, 6);
}

bool WaveformTile::eventFilter(QObject *watched, QEvent *event)
{
    // 鼠标在波形图上移动(没按键也会收到，见构造函数里的 setMouseTracking)：靠近名字的位置就把名字放出来
    if (watched == m_view && event->type() == QEvent::MouseMove) {
        const QPoint pos = m_view->mapTo(this, static_cast<QMouseEvent *>(event)->position().toPoint());
        setTitleSuppressed(!titleHotZone().contains(pos));
        m_quickBar->setVisible(!titleHotZone().contains(pos));
    }
    if (watched == m_channelMenu && event->type() == QEvent::MouseButtonRelease) {
        QAction *action = m_channelMenu->activeAction();  // 鼠标下面的那一项
        if (action && action->isCheckable() && action->isEnabled()) {
            action->trigger();  // 切换勾选，会发 toggled 信号
            return true;        // 不交给菜单，菜单就不会关
        }
    }
    return Tile::eventFilter(watched, event);
}

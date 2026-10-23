#include "ui/waveformtile.h"

#include <QEvent>
#include <QJsonArray>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QToolButton>

#include "data/channelstore.h"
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

WaveformTile::WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new WaveformView(store, window, this))
    , m_channelMenu(new QMenu(this))
{
    // 菜单每次打开前现做：通道数量和名称随时会变
    connect(m_channelMenu, &QMenu::aboutToShow, this, &WaveformTile::rebuildChannelMenu);

    // 菜单默认点一下就关，选多个通道要反复打开很烦。装一个事件过滤器，
    // 在菜单处理鼠标松开之前截住它，自己切换勾选状态，菜单就不关了
    m_channelMenu->installEventFilter(this);

    auto *channelButton = new QToolButton(this);
    channelButton->setText(tr("通道"));
    channelButton->setMenu(m_channelMenu);
    channelButton->setPopupMode(QToolButton::InstantPopup);  // 点按钮直接弹菜单

    addHeaderWidget(channelButton);
    setContent(m_view);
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
    for (int i = 0; i < m_store->count(); ++i) {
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
    }
}

// 保存：{"showAll": false, "channels": [0, 1, 2], "yAuto": false, "yMin": -2.5, "yMax": 2.5}
QJsonObject WaveformTile::saveSettings() const
{
    QJsonArray channels;
    for (int index : m_view->shownChannels())
        channels.append(index);

    QJsonObject settings{{"showAll", m_view->showsAllChannels()}, {"channels", channels}, {"yAuto", m_view->isAutoY()}};
    if (!m_view->isAutoY()) {
        settings.insert("yMin", m_view->yMin());
        settings.insert("yMax", m_view->yMax());
    }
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
}

// 事件过滤器：被"过滤"的对象(这里是菜单)收到的每个事件，都先交给这个函数看一眼。
// 返回 true 表示"我处理了，不用再给菜单"，返回 false 表示照常交给菜单
bool WaveformTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_channelMenu && event->type() == QEvent::MouseButtonRelease) {
        QAction *action = m_channelMenu->activeAction();  // 鼠标下面的那一项
        if (action && action->isCheckable() && action->isEnabled()) {
            action->trigger();  // 切换勾选，会发 toggled 信号
            return true;        // 不交给菜单，菜单就不会关
        }
    }
    return Tile::eventFilter(watched, event);
}

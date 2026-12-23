#include "ui/tile.h"

#include "data/timewindow.h"
#include "ui/revealhover.h"

#include <QStyle>

#include <QAbstractButton>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QEnterEvent>
#include <QEvent>
#include <QGraphicsOpacityEffect>
#include <QJsonValue>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QHoverEvent>
#include <QPainter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include "ui/theme.h"

namespace {

constexpr int kGripSize = 14;
constexpr int kFadeInMs = 250;   // 鼠标移上来：名称、✕、缩放把手淡入
constexpr int kFadeOutMs = 800;  // 移开：慢一点淡出

QString chromeModeKey(Tile::ChromeMode mode)
{
    switch (mode) {
    case Tile::ChromeMode::Always: return QStringLiteral("always");
    case Tile::ChromeMode::Never: return QStringLiteral("never");
    case Tile::ChromeMode::Hover: break;
    }
    return QStringLiteral("hover");
}

bool chromeModeFromKey(const QString &key, Tile::ChromeMode *mode)
{
    if (key == QLatin1String("always")) *mode = Tile::ChromeMode::Always;
    else if (key == QLatin1String("hover")) *mode = Tile::ChromeMode::Hover;
    else if (key == QLatin1String("never")) *mode = Tile::ChromeMode::Never;
    else return false;
    return true;
}

// 右下角的缩放把手：画三条斜线，鼠标放上去变成斜向箭头。
// 只负责画和改鼠标形状，拖动由页面(TileCanvas)处理
class ResizeGrip : public QWidget
{
public:
    explicit ResizeGrip(QWidget *parent)
        : QWidget(parent)
    {
        setFixedSize(kGripSize, kGripSize);
        setCursor(Qt::SizeFDiagCursor);
        setToolTip(QObject::tr("拖动改变大小"));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(Theme::color(QStringLiteral("disabledText")), 1.2));
        for (int offset : {4, 8, 12})
            painter.drawLine(QPointF(kGripSize - 2, kGripSize - offset), QPointF(kGripSize - offset, kGripSize - 2));
    }
};

} // namespace

Tile::Tile(const QString &title, QWidget *parent)
    : QFrame(parent)
    , m_name(title)
    , m_title(new QLabel(title, this))
    , m_close(new QToolButton(this))
    , m_layout(new QVBoxLayout(this))
    , m_grip(new ResizeGrip(this))
    , m_badge(new QLabel(this))
{
    setProperty("role", "tile");  // 外观在 theme.qss 里按 role 定义
    m_title->setProperty("role", "tileTitle");  // 半透明底色的小标签，压在内容上也看得清
    m_badge->setProperty("role", "tileBadge");
    m_badge->setAlignment(Qt::AlignCenter);
    m_badge->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_badge->hide();
    m_title->setTextFormat(Qt::RichText);       // 按 HTML 显示：波形图在通道名前面画带颜色的小方块
    // 按 HTML 显示的标签默认会自己接住鼠标按下(为了点文字里的链接)，按下传不到页面，就按住名字拖不动了。
    // 标签里没有链接，不要它处理鼠标：按下照常交给页面去拖动(双击改名由 eventFilter 处理，不受影响)
    m_title->setTextInteractionFlags(Qt::NoTextInteraction);
    m_title->setText(m_name.toHtmlEscaped());
    m_title->setCursor(Qt::OpenHandCursor);     // 提示：按住名字可以拖动
    m_title->setToolTip(tr("按住拖动，双击改名，右键看更多操作"));
    m_title->installEventFilter(this);          // 双击名字改名，见 eventFilter

    m_close->setObjectName(QStringLiteral("closeButton"));
    m_close->setAutoRaise(true);
    Theme::setButtonIcon(m_close, QStringLiteral("close"), QStringLiteral("mutedText"), 11, QStringLiteral("danger"));
    m_close->setToolTip(tr("关闭"));
    // 只发信号，删不删由页面决定：控件不应该自己删自己
    connect(m_close, &QToolButton::clicked, this, [this] {
        if (!m_layoutLocked)
            emit closeRequested(this);
    });

    // 布局里只有内容。名字、✕、把手都不在布局里，自己摆位置盖在内容上，所以不占一点高度
    m_layout->setContentsMargins(4, 4, 4, 4);

    // 名称、✕、缩放把手淡入淡出：各挂一个透明度效果，完全显示时关掉(不走离屏绘制)
    m_titleEffect = new QGraphicsOpacityEffect(m_title);
    m_closeEffect = new QGraphicsOpacityEffect(m_close);
    m_gripEffect = new QGraphicsOpacityEffect(m_grip);
    m_title->setGraphicsEffect(m_titleEffect);
    m_close->setGraphicsEffect(m_closeEffect);
    m_grip->setGraphicsEffect(m_gripEffect);
    m_chromeFade = new QVariantAnimation(this);
    m_chromeFade->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_chromeFade, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        applyChromeOpacity(value.toDouble());
    });

    applyChromeOpacity(0.0);
    // 鼠标附近的局部亮边(跟侧边栏一样)：画在最上层的覆盖层上，不会被示波器这类画满整块的内容盖住
    RevealHover::attachOverlay(this);
}

QString Tile::title() const
{
    return m_name;
}

void Tile::setTitle(const QString &title)
{
    if (m_name == title)
        return;
    m_name = title;
    refreshTitle();
    titleChanged(title);
    emit titleTextChanged(title);
}

void Tile::refreshTitle()
{
    const QString text = titleText();  // 虚函数：子类可以显示别的(波形图显示通道名)
    if (m_title->text() == text)
        return;
    m_title->setText(text);
    placeOverlays();
    titleSizeChanged(m_title->size());
}

void Tile::titleDoubleClicked()
{
    rename();
}

void Tile::setTitleToolTip(const QString &tip)
{
    m_title->setToolTip(tip);
}

QSize Tile::titleSize() const
{
    return m_title->sizeHint();
}

void Tile::setTitleSuppressed(bool suppressed)
{
    if (m_titleSuppressed == suppressed)
        return;
    m_titleSuppressed = suppressed;
    m_title->setVisible(titleVisible());
}

bool Tile::operate(const QJsonValue &, QString *error)
{
    if (error) *error = tr("控件「%1」不支持直接操作").arg(title());
    return false;
}

bool Tile::titleVisible() const
{
    if (m_titleSuppressed)
        return false;
    switch (titleMode()) {
    case ChromeMode::Always: return true;
    case ChromeMode::Never: return false;
    case ChromeMode::Hover: break;
    }
    return (m_hovered && !m_chromeIdle) || m_chromeOpacity > 0.0;
}

// 能按住拖动的地方：名字标签，或者控件四周 8 像素的边(内容外面那一圈)。
// 名字藏起来、或者不好按的时候，抓边也能拖
bool Tile::isInHeader(const QPoint &pos) const
{
    if (m_layoutLocked)
        return false;
    if (isDragAnywhere() && rect().contains(pos))
        return true;
    if (m_title->isVisible() && m_title->geometry().contains(pos))
        return true;
    if (!allowsEdgeDrag())
        return false;
    const QMargins margins = m_layout->contentsMargins();
    return rect().contains(pos) && !rect().marginsRemoved(margins).contains(pos);
}

QPoint Tile::titlePosition(const QSize &) const
{
    return {12, 12};  // 内容的左上角往里一点
}

void Tile::placeOverlays()
{
    // 名字常不常驻是子类的虚函数决定的。构造函数里调虚函数只会调到基类版本，
    // 所以显示 / 隐藏放在这里：子类构造时调 setContent 会走到这，那时已经是子类的版本了
    m_title->setVisible(titleVisible());
    m_title->adjustSize();  // 标签不在布局里，没人帮它算大小，要自己按文字(和 qss 里的内边距)调一下
    m_title->move(titlePosition(m_title->size()));
    m_close->adjustSize();
    m_close->move(width() - m_close->width() - 4, 4);
    m_grip->move(width() - kGripSize - 2, height() - kGripSize - 2);
    // raise：叠在同一个父控件里的子控件，后 raise 的在最上面，跟画图时后画的盖住先画的一样
    m_title->raise();
    m_close->raise();
    m_grip->raise();
    if (m_badge->isVisible()) {
        m_badge->adjustSize();
        m_badge->move((width() - m_badge->width()) / 2, (height() - m_badge->height()) / 2);
        m_badge->raise();
    }
}

void Tile::setIdentifyBadge(const QString &text, bool highlighted)
{
    m_badge->setText(text);
    m_badge->setVisible(!text.isEmpty());
    if (property("identified").toBool() != highlighted) {
        setProperty("identified", highlighted);
        // 动态属性变了，样式表不会自己重算：先取消再重新套一次
        style()->unpolish(this);
        style()->polish(this);
    }
    placeOverlays();
}

void Tile::enableSettings()
{
    m_hasSettings = true;  // 设置只在右键菜单里(右上角不放 ⚙，免得挡住内容)
}

void Tile::setContent(QWidget *content)
{
    m_layout->addWidget(content, 1);
    placeOverlays();  // 名字、✕、把手要盖在内容上面
}

QJsonObject Tile::toJson() const
{
    QJsonObject json{
        {"type", typeName()},
        {"title", title()},
        {"x", m_gridRect.x()},
        {"y", m_gridRect.y()},
        {"w", m_gridRect.width()},
        {"h", m_gridRect.height()},
        {"settings", saveSettings()},
    };
    // 「显示」只存用户改过的；没有这一项(包括旧布局)就用这种控件的默认值
    QJsonObject chrome;
    if (m_titleModeSet)
        chrome.insert("title", chromeModeKey(m_titleMode));
    if (m_controlsMode != ChromeMode::Hover)
        chrome.insert("controls", chromeModeKey(m_controlsMode));
    if (!chrome.isEmpty())
        json.insert("chrome", chrome);
    return json;
}

void Tile::loadJson(const QJsonObject &json)
{
    setTitle(json.value("title").toString(title()));
    const QJsonObject chrome = json.value("chrome").toObject();
    ChromeMode mode;
    if (chromeModeFromKey(chrome.value("title").toString(), &mode) && titleModeConfigurable())
        setTitleMode(mode);
    if (chromeModeFromKey(chrome.value("controls").toString(), &mode))
        setControlsMode(mode);
    m_gridRect = QRect(json.value("x").toInt(), json.value("y").toInt(),
                       json.value("w").toInt(defaultGridSize().width()),
                       json.value("h").toInt(defaultGridSize().height()));
    loadSettings(json.value("settings").toObject());
}

// 控件大小变了：✕ 跟着挪到右上角，把手挪到右下角，名字按子类说的位置重新摆
void Tile::resizeEvent(QResizeEvent *event)
{
    QFrame::resizeEvent(event);
    placeOverlays();
}

// 右键菜单。contextMenuEvent 是"有人在这里点了右键"时 Qt 调用的虚函数：
// 里面的波形图、仪表这些自己不处理右键，事件就一层层往外交，最后到这里。
// 这里处理掉(默认就是 accept)，页面就不会再弹它自己的「添加控件」菜单
void Tile::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    fillContextMenu(&menu);
    if (!menu.isEmpty())
        menu.addSeparator();
    if (m_hasSettings)
        menu.addAction(tr("设置…"), this, [this] { openSettings(); });
    if (canRename() && !m_layoutLocked)
        menu.addAction(tr("重命名…"), this, &Tile::rename);
    addDisplayMenu(&menu);
    menu.addSeparator();
    QAction *floatAction = menu.addAction(m_floating ? tr("放回工作台") : tr("在独立窗口中打开"));
    floatAction->setEnabled(!m_layoutLocked);
    connect(floatAction, &QAction::triggered, this, [this] {
        // 菜单关掉之后再换窗口：现在还在这个控件的右键事件里
        QMetaObject::invokeMethod(this, [this] { emit floatToggleRequested(this); }, Qt::QueuedConnection);
    });
    QAction *close = menu.addAction(tr("关闭"));
    close->setEnabled(!m_layoutLocked);
    // exec：弹出菜单，等用户选完(或点别处取消)才返回，返回选中的那一项
    if (menu.exec(event->globalPos()) == close && !m_layoutLocked)
        emit closeRequested(this);  // 菜单关掉之后再发：页面收到信号会删掉这个控件
}

void Tile::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_relocating = false;
}

void Tile::setFloating(bool floating)
{
    m_floating = floating;
}

void Tile::setChromeVisible(bool visible)
{
    m_hovered = visible;
    startChromeFade();
}

// 名字、✕、缩放把手平时藏着，鼠标在控件顶上停够时间才显示(参数表这种想让顶上那一条给内容用)
void Tile::setChromeRevealDelay(int ms)
{
    m_chromeRevealDelay = qMax(0, ms);
    if (m_chromeRevealDelay <= 0 || m_chromeHoverPoll)
        return;
    m_chromeHoverPoll = new QTimer(this);
    m_chromeHoverPoll->setInterval(60);
    connect(m_chromeHoverPoll, &QTimer::timeout, this,
            [this] { updateChromeHover(mapFromGlobal(QCursor::pos())); });
    m_chromeRevealTimer = new QTimer(this);
    m_chromeRevealTimer->setSingleShot(true);
    connect(m_chromeRevealTimer, &QTimer::timeout, this, [this] { setChromeVisible(true); });
}

// 鼠标停在顶上那一条(名字、✕ 所在的高度)、并且停住不动够久才显示名字和 ✕；停在别处、或者还在动，
// 就藏起来，把顶上那一条让给内容。按位置判断而不是按"鼠标移进来"，所以鼠标从表格中间扫过不会闪出来
void Tile::updateChromeHover(const QPoint &pos)
{
    if (m_chromeRevealDelay <= 0 || !m_chromeHoverPoll)
        return;
    if (!rect().contains(pos)) {
        m_chromeHoverPoll->stop();
        m_chromeRevealTimer->stop();
        setChromeVisible(false);
        return;
    }
    // 顶上那一条的高度：名字、✕ 所在的地方
    const int top = qMax(m_title->sizeHint().height(), m_close->sizeHint().height()) + 8;
    if (pos.y() > top) {
        m_chromeRevealTimer->stop();
        setChromeVisible(false);
        return;
    }
    // 得停住不动才行。动了(超过几个像素，免得手抖)就重新计时，停够 delay 才显示。
    // 显示出来以后再动不管，那是要去点 ✕
    if ((pos - m_chromeHoverAnchor).manhattanLength() > 3) {
        m_chromeHoverAnchor = pos;
        m_chromeRevealTimer->stop();
        return;
    }
    if (!m_chromeRevealTimer->isActive() && m_chromeOpacity < 1.0)
        m_chromeRevealTimer->start(m_chromeRevealDelay);
}

void Tile::setChromeIdle(bool idle)
{
    if (m_chromeIdle == idle)
        return;
    m_chromeIdle = idle;
    startChromeFade();
}

void Tile::setTitleMode(ChromeMode mode)
{
    m_titleMode = mode;
    m_titleModeSet = true;
    applyChromeOpacity(m_chromeOpacity);
    placeOverlays();
}

void Tile::setControlsMode(ChromeMode mode)
{
    m_controlsMode = mode == ChromeMode::Always ? ChromeMode::Always : ChromeMode::Hover;  // ✕、把手不能不显示
    applyChromeOpacity(m_chromeOpacity);
}

// 鼠标移上来才显示的东西：往该有的透明度淡过去(进来快、出去慢)
void Tile::startChromeFade()
{
    const double target = (m_hovered && !m_chromeIdle) ? 1.0 : 0.0;
    m_chromeFade->stop();
    // 原生视图(内容是原生视图的控件)的名字、按钮：平台设不了透明度时直接出现 / 消失
    if ((m_nativeChrome && !setNativeChromeOpacity(m_close, m_chromeOpacity)) || target == m_chromeOpacity) {
        applyChromeOpacity(target);
        return;
    }
    applyChromeOpacity(m_chromeOpacity);  // 要显示时先让它们出来(淡入从现在的透明度开始)
    m_chromeFade->setDuration(target > m_chromeOpacity ? kFadeInMs : kFadeOutMs);
    m_chromeFade->setStartValue(m_chromeOpacity);
    m_chromeFade->setEndValue(target);
    m_chromeFade->start();
}

void Tile::applyChromeOpacity(double opacity)
{
    m_chromeOpacity = opacity;
    const bool showing = m_hovered && !m_chromeIdle;
    // 缩放把手不跟着「停住才显示」那一套：鼠标一进控件就出来，不然要拖大小还得先在右下角停半秒
    const double gripOpacity = m_chromeRevealDelay > 0 ? (m_pointerInside ? 1.0 : 0.0) : opacity;
    auto apply = [&](QWidget *widget, QGraphicsOpacityEffect *effect, double value, bool visible) {
        if (m_nativeChrome) {
            widget->setVisible(visible);  // 先显示(创建好系统视图)再设透明度
            setNativeChromeOpacity(widget, value);
            return;
        }
        effect->setOpacity(value);
        effect->setEnabled(value < 1.0);
        widget->setVisible(visible);
    };
    apply(m_title, m_titleEffect, titleMode() == ChromeMode::Hover ? opacity : 1.0, titleVisible());
    // ✕ 跟名字一样(停住才显示)；把手只看鼠标在不在控件上
    const bool closeVisible = !m_layoutLocked && (m_cornerClose
        ? m_inCloseCorner && m_pointerInside
        : m_controlsMode == ChromeMode::Always || showing || opacity > 0.0);
    const bool gripVisible =
        !m_layoutLocked && (m_controlsMode == ChromeMode::Always || gripOpacity > 0.0);
    apply(m_close, m_closeEffect, !m_cornerClose && m_controlsMode == ChromeMode::Hover ? opacity : 1.0, closeVisible);
    apply(m_grip, m_gripEffect, m_controlsMode == ChromeMode::Hover ? gripOpacity : 1.0, gripVisible);
    chromeOpacityChanged(opacity);
}

// 右键「显示」：名称标签、✕ 和缩放把手平时怎么显示
void Tile::addDisplayMenu(QMenu *menu)
{
    QMenu *display = menu->addMenu(tr("显示"));
    // 分组标题：不可点的一行(菜单的分节标题在现在的样式下不显示文字)
    auto addHeader = [display](const QString &text) {
        if (!display->isEmpty())
            display->addSeparator();
        display->addAction(text)->setEnabled(false);
    };
    auto addChoice = [this, display](const QString &text, bool checked, auto apply) {
        QAction *action = display->addAction(text, this, apply);
        action->setCheckable(true);
        action->setChecked(checked);
    };
    if (titleModeConfigurable()) {
        addHeader(tr("名称"));
        addChoice(tr("始终显示"), titleMode() == ChromeMode::Always, [this] { setTitleMode(ChromeMode::Always); });
        addChoice(tr("鼠标悬停时显示"), titleMode() == ChromeMode::Hover, [this] { setTitleMode(ChromeMode::Hover); });
        addChoice(tr("不显示"), titleMode() == ChromeMode::Never, [this] { setTitleMode(ChromeMode::Never); });
    }
    addHeader(m_cornerClose ? tr("缩放按钮") : tr("关闭和缩放按钮"));
    addChoice(tr("始终显示"), m_controlsMode == ChromeMode::Always, [this] { setControlsMode(ChromeMode::Always); });
    addChoice(tr("鼠标悬停时显示"), m_controlsMode == ChromeMode::Hover, [this] { setControlsMode(ChromeMode::Hover); });
}

QSize Tile::contentAreaSize() const
{
    // 按控件现在的大小算，不读布局的位置：窗口还没显示时布局还没排过，读出来是负的
    return contentsRect().marginsRemoved(m_layout->contentsMargins()).size();
}

void Tile::makeChromeNative()
{
    // 只把这几个小部件变成原生视图，不连带外层(控件、工作台)：外层变成原生视图后
    // 整个工作台每帧都走子视图的慢速复制，示波器帧率明显下降；外层的原生视图也不受工作台裁剪
    m_nativeChrome = true;
    // 原生视图套不了 Qt 的透明度效果：去掉，改由子类设系统视图的透明度(见 setNativeChromeOpacity)
    for (QWidget *w : {static_cast<QWidget *>(m_title), static_cast<QWidget *>(m_close), m_grip})
        w->setGraphicsEffect(nullptr);
    m_titleEffect = m_closeEffect = m_gripEffect = nullptr;
    for (QWidget *w : {static_cast<QWidget *>(m_title), static_cast<QWidget *>(m_close), m_grip,
                       static_cast<QWidget *>(m_badge)})
    {
        w->setAttribute(Qt::WA_TranslucentBackground);  // 原生视图默认不透明，不设会是黑方块
        w->setAttribute(Qt::WA_DontCreateNativeAncestors);
        w->setAttribute(Qt::WA_NativeWindow);
    }
    installEventFilter(this);  // 显示后把名字、按钮提到网页上面，见 eventFilter
    placeOverlays();
}

void Tile::setLayoutLocked(bool locked)
{
    m_layoutLocked = locked;
    m_handlePressed = false;
    m_handleDragging = false;
    applyChromeOpacity(m_chromeOpacity);
}

// 鼠标直接移到里面的子控件(比如波形图)上，外面的 Tile 也会先收到"进来"，所以在这一层管就够了
void Tile::revealCloseInCorner()
{
    m_cornerClose = true;
    // 子控件覆盖整张波形图，HoverMove 仍会向上传递到外框。
    setAttribute(Qt::WA_Hover);
    installEventFilter(this);
    applyChromeOpacity(m_chromeOpacity);
}

void Tile::updateCloseCorner(const QPoint &pos)
{
    const bool inside = rect().contains(pos) && m_close->geometry().adjusted(-6, -6, 6, 6).contains(pos);
    if (inside == m_inCloseCorner) return;
    m_inCloseCorner = inside;
    applyChromeOpacity(m_chromeOpacity);
}

void Tile::enterEvent(QEnterEvent *event)
{
    m_pointerInside = true;
    if (m_cornerClose) updateCloseCorner(event->position().toPoint());
    if (m_chromeRevealDelay > 0) {
        // 先不显示：等鼠标在顶上停住不动够久(见 updateChromeHover)。
        // 进来之后一直看着位置：挪到别处、或者一直在动，都不显示
        m_chromeHoverAnchor = mapFromGlobal(QCursor::pos());
        m_chromeHoverPoll->start();
        updateChromeHover(m_chromeHoverAnchor);
        applyChromeOpacity(m_chromeOpacity);  // 缩放把手跟着进来，名字、✕ 还要等
    } else {
        setChromeVisible(true);
    }
    QFrame::enterEvent(event);
}

void Tile::leaveEvent(QEvent *event)
{
    m_pointerInside = false;
    m_inCloseCorner = false;
    if (m_chromeHoverPoll)
        m_chromeHoverPoll->stop();
    if (m_chromeRevealTimer)
        m_chromeRevealTimer->stop();
    setChromeVisible(false);
    QFrame::leaveEvent(event);
}

void Tile::rename()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("重命名"), tr("控件名称："), QLineEdit::Normal, title(), &ok);
    if (ok && !name.trimmed().isEmpty())
        setTitle(name.trimmed());
}

void Tile::setDragHandle(QWidget *handle)
{
    if (m_dragHandle) m_dragHandle->removeEventFilter(this);
    m_dragHandle = handle;
    if (handle) handle->installEventFilter(this);  // 它收到的鼠标事件先到 eventFilter 看一眼
}

bool Tile::eventFilter(QObject *watched, QEvent *event)
{
    if (m_cornerClose && watched == this && event->type() == QEvent::HoverMove)
        updateCloseCorner(static_cast<QHoverEvent *>(event)->position().toPoint());
    if (m_nativeChrome && watched == this && event->type() == QEvent::Show) {
        // 网页的原生视图在显示时才挂上来，会盖住先建好的名字、按钮：等它挂好再把名字、按钮提上来
        QTimer::singleShot(0, this, [this] { placeOverlays(); });
    }
    if (watched == m_title && event->type() == QEvent::MouseButtonDblClick) {
        if (!m_layoutLocked || !canRename())
            titleDoubleClicked();  // 波形的通道选择在锁定时仍然可用
        return true;
    }

    // 拖动把手(按钮)：按下照常交给它(按钮显示按下的样子)；移动超过几个像素才算拖，
    // 开始拖时取消按钮的按下状态，之后的移动、松手都由这里交给页面，按钮收不到，也就不会发命令
    if (watched == m_dragHandle && !m_layoutLocked) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        switch (event->type()) {
        case QEvent::MouseButtonPress:
            if (mouse->button() == Qt::LeftButton) {
                m_handlePressed = true;
                m_handlePress = mouse->globalPosition().toPoint();
            }
            break;
        case QEvent::MouseMove: {
            if (!m_handlePressed)
                break;
            const QPoint global = mouse->globalPosition().toPoint();
            if (!m_handleDragging) {
                // startDragDistance：系统规定的"移动多少像素才算拖"，一般是 10 像素左右，手抖不会误判
                if ((global - m_handlePress).manhattanLength() < QApplication::startDragDistance())
                    break;
                m_handleDragging = true;
                if (auto *button = qobject_cast<QAbstractButton *>(m_dragHandle))
                    button->setDown(false);  // 按钮弹起来：这次不算点击
                emit handleDragStarted(this, m_handlePress);
            }
            emit handleDragMoved(global);
            return true;
        }
        case QEvent::MouseButtonRelease:
            if (mouse->button() != Qt::LeftButton)
                break;
            m_handlePressed = false;
            if (m_handleDragging) {
                m_handleDragging = false;
                emit handleDragFinished();
                return true;  // 拖过了：松手不交给按钮，不发命令
            }
            break;
        default:
            break;
        }
    }
    return QFrame::eventFilter(watched, event);
}

qsizetype Tile::displayLag() const
{
    return m_timeWindow ? m_timeWindow->displayLag() : 0;
}

bool Tile::isTimeFrozen() const
{
    return m_timeWindow && m_timeWindow->isFrozen();
}

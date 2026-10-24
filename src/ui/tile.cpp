#include "ui/tile.h"

#include <QEnterEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

constexpr int kGripSize = 14;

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
        painter.setPen(QPen(QColor(0x5a, 0x5f, 0x66), 1.2));
        for (int offset : {4, 8, 12})
            painter.drawLine(QPointF(kGripSize - 2, kGripSize - offset), QPointF(kGripSize - offset, kGripSize - 2));
    }
};

} // namespace

Tile::Tile(const QString &title, QWidget *parent)
    : QFrame(parent)
    , m_headerBar(new QWidget(this))
    , m_title(new QLabel(title, m_headerBar))
    , m_header(new QHBoxLayout(m_headerBar))
    , m_layout(new QVBoxLayout(this))
    , m_grip(new ResizeGrip(this))
{
    setProperty("role", "tile");  // 外观在 dark.qss 里按 role 定义
    m_title->setProperty("role", "tileTitle");
    m_title->setCursor(Qt::OpenHandCursor);  // 提示：按住标题可以拖动
    m_title->setToolTip(tr("按住拖动，双击改名"));
    m_title->installEventFilter(this);       // 双击标题改名，见 eventFilter

    m_headerBar->setProperty("role", "tileHeader");  // 底色在 dark.qss 里，跟控件一样，盖在内容上面看不出接缝
    m_headerBar->setAttribute(Qt::WA_StyledBackground);  // 普通 QWidget 默认不画 qss 里的背景，要打开这个

    auto *close = new QToolButton(m_headerBar);
    close->setObjectName(QStringLiteral("closeButton"));
    close->setText(QStringLiteral("✕"));
    close->setToolTip(tr("关闭"));
    // 只发信号，删不删由页面决定：控件不应该自己删自己
    connect(close, &QToolButton::clicked, this, [this] { emit closeRequested(this); });

    m_header->setContentsMargins(8, 4, 8, 4);
    m_header->setSpacing(2);
    m_header->addWidget(m_title);
    m_header->addStretch();
    m_header->addWidget(close);

    // 布局里只有内容。标题栏不在布局里，所以它显示 / 隐藏时内容不会跟着上下跳
    m_layout->setContentsMargins(8, 8, 8, 8);
    m_layout->setSpacing(4);

    setChromeVisible(false);
}

QString Tile::title() const
{
    return m_title->text();
}

void Tile::setTitle(const QString &title)
{
    m_title->setText(title);
}

bool Tile::isInHeader(const QPoint &pos) const
{
    return m_headerBar->isVisible() && m_headerBar->geometry().contains(pos);
}

void Tile::addHeaderWidget(QWidget *widget)
{
    m_header->insertWidget(m_header->count() - 1, widget);  // 最后一个是关闭按钮，插在它前面
}

void Tile::addSettingsButton()
{
    auto *settings = new QToolButton(m_headerBar);
    settings->setText(QStringLiteral("⚙"));
    settings->setToolTip(tr("设置"));
    connect(settings, &QToolButton::clicked, this, [this] { openSettings(); });
    addHeaderWidget(settings);
}

void Tile::setContent(QWidget *content)
{
    m_layout->addWidget(content, 1);
    m_headerBar->raise();  // 标题栏和把手要盖在内容上面
    m_grip->raise();
}

QJsonObject Tile::toJson() const
{
    return {
        {"type", typeName()},
        {"title", title()},
        {"x", m_gridRect.x()},
        {"y", m_gridRect.y()},
        {"w", m_gridRect.width()},
        {"h", m_gridRect.height()},
        {"settings", saveSettings()},
    };
}

void Tile::loadJson(const QJsonObject &json)
{
    setTitle(json.value("title").toString(title()));
    m_gridRect = QRect(json.value("x").toInt(), json.value("y").toInt(),
                       json.value("w").toInt(defaultGridSize().width()),
                       json.value("h").toInt(defaultGridSize().height()));
    loadSettings(json.value("settings").toObject());
}

// 控件大小变了：标题栏跟着变宽(左右上各让出 1 像素，不盖住边框)，把手挪到右下角
void Tile::resizeEvent(QResizeEvent *event)
{
    QFrame::resizeEvent(event);
    m_headerBar->setGeometry(1, 1, width() - 2, m_headerBar->sizeHint().height());
    m_grip->move(width() - kGripSize - 2, height() - kGripSize - 2);
    m_headerBar->raise();
    m_grip->raise();
}

void Tile::setChromeVisible(bool visible)
{
    m_headerBar->setVisible(visible);
    m_grip->setVisible(visible);
}

// 鼠标直接移到里面的子控件(比如波形图)上，外面的 Tile 也会先收到"进来"，所以在这一层管就够了。
// 点开标题栏里的菜单时 Qt 也会发一次"离开"，标题栏先藏起来；菜单关掉时鼠标还在控件上，会再收到"进来"
void Tile::enterEvent(QEnterEvent *event)
{
    setChromeVisible(true);
    QFrame::enterEvent(event);
}

void Tile::leaveEvent(QEvent *event)
{
    setChromeVisible(false);
    QFrame::leaveEvent(event);
}

bool Tile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_title && event->type() == QEvent::MouseButtonDblClick) {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("改名"), tr("控件名称："),
                                                   QLineEdit::Normal, title(), &ok);
        if (ok && !name.trimmed().isEmpty())
            setTitle(name.trimmed());
        return true;
    }
    return QFrame::eventFilter(watched, event);
}

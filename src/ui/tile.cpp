#include "ui/tile.h"

#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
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
    , m_title(new QLabel(title, this))
    , m_close(new QToolButton(this))
    , m_header(new QHBoxLayout)
    , m_layout(new QVBoxLayout(this))
    , m_grip(new ResizeGrip(this))
{
    setProperty("role", "tile");  // 外观在 dark.qss 里按 role 定义
    m_title->setProperty("role", "tileTitle");
    m_title->setCursor(Qt::OpenHandCursor);  // 提示：按住标题可以拖动
    m_title->setToolTip(tr("按住拖动，双击改名，右键看更多操作"));
    m_title->installEventFilter(this);       // 双击标题改名，见 eventFilter

    m_close->setObjectName(QStringLiteral("closeButton"));
    m_close->setText(QStringLiteral("✕"));
    m_close->setToolTip(tr("关闭"));
    // 藏起来时也占着位置：不然 ✕ 一出一没，标题栏高度跟着变，内容会上下跳
    QSizePolicy keep = m_close->sizePolicy();
    keep.setRetainSizeWhenHidden(true);
    m_close->setSizePolicy(keep);
    // 只发信号，删不删由页面决定：控件不应该自己删自己
    connect(m_close, &QToolButton::clicked, this, [this] { emit closeRequested(this); });

    m_header->setSpacing(2);
    m_header->addWidget(m_title);
    m_header->addStretch();
    m_header->addWidget(m_close);

    m_layout->setContentsMargins(8, 2, 8, 8);
    m_layout->setSpacing(2);
    m_layout->addLayout(m_header);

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
    return m_header->geometry().contains(pos);
}

void Tile::enableSettings()
{
    m_hasSettings = true;
}

void Tile::setContent(QWidget *content)
{
    m_layout->addWidget(content, 1);
    m_grip->raise();  // 把手要盖在内容上面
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

// 控件大小变了，把手跟着挪到右下角
void Tile::resizeEvent(QResizeEvent *event)
{
    QFrame::resizeEvent(event);
    m_grip->move(width() - kGripSize - 2, height() - kGripSize - 2);
    m_grip->raise();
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
    menu.addAction(tr("改名…"), this, &Tile::rename);
    menu.addSeparator();
    QAction *close = menu.addAction(tr("关闭"));
    // exec：弹出菜单，等用户选完(或点别处取消)才返回，返回选中的那一项
    if (menu.exec(event->globalPos()) == close)
        emit closeRequested(this);  // 菜单关掉之后再发：页面收到信号会删掉这个控件
}

void Tile::setChromeVisible(bool visible)
{
    m_close->setVisible(visible);
    m_grip->setVisible(visible);
}

// 鼠标直接移到里面的子控件(比如波形图)上，外面的 Tile 也会先收到"进来"，所以在这一层管就够了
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

void Tile::rename()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("改名"), tr("控件名称："), QLineEdit::Normal, title(), &ok);
    if (ok && !name.trimmed().isEmpty())
        setTitle(name.trimmed());
}

bool Tile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_title && event->type() == QEvent::MouseButtonDblClick) {
        rename();
        return true;
    }
    return QFrame::eventFilter(watched, event);
}

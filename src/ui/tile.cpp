#include "ui/tile.h"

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
    , m_title(new QLabel(title, this))
    , m_header(new QHBoxLayout)
    , m_layout(new QVBoxLayout(this))
    , m_grip(new ResizeGrip(this))
{
    setProperty("role", "tile");  // 外观在 dark.qss 里按 role 定义
    m_title->setProperty("role", "tileTitle");
    m_title->setCursor(Qt::OpenHandCursor);  // 提示：按住标题可以拖动
    m_title->setToolTip(tr("按住拖动，双击改名"));
    m_title->installEventFilter(this);       // 双击标题改名，见 eventFilter

    auto *close = new QToolButton(this);
    close->setObjectName(QStringLiteral("closeButton"));
    close->setText(QStringLiteral("✕"));
    close->setToolTip(tr("关闭"));
    // 只发信号，删不删由页面决定：控件不应该自己删自己
    connect(close, &QToolButton::clicked, this, [this] { emit closeRequested(this); });

    m_header->setSpacing(2);
    m_header->addWidget(m_title);
    m_header->addStretch();
    m_header->addWidget(close);

    m_layout->setContentsMargins(8, 4, 8, 8);
    m_layout->setSpacing(4);
    m_layout->addLayout(m_header);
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

void Tile::addHeaderWidget(QWidget *widget)
{
    m_header->insertWidget(m_header->count() - 1, widget);  // 最后一个是关闭按钮，插在它前面
}

void Tile::addSettingsButton()
{
    auto *settings = new QToolButton(this);
    settings->setText(QStringLiteral("⚙"));
    settings->setToolTip(tr("设置"));
    connect(settings, &QToolButton::clicked, this, [this] { openSettings(); });
    addHeaderWidget(settings);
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

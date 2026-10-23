#include "ui/tile.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

Tile::Tile(const QString &title, QWidget *parent)
    : QFrame(parent)
    , m_title(new QLabel(title, this))
    , m_header(new QHBoxLayout)
    , m_layout(new QVBoxLayout(this))
{
    setProperty("role", "tile");  // 外观在 dark.qss 里按 role 定义
    m_title->setProperty("role", "tileTitle");

    auto *close = new QToolButton(this);
    close->setObjectName(QStringLiteral("closeButton"));
    close->setText(QStringLiteral("✕"));
    close->setToolTip(tr("关闭"));
    // 只发信号，删不删由工作台决定：控件不应该自己删自己
    connect(close, &QToolButton::clicked, this, [this] { emit closeRequested(this); });

    m_header->setSpacing(4);
    m_header->addWidget(m_title);
    m_header->addStretch();
    m_header->addWidget(close);

    m_layout->setContentsMargins(8, 6, 8, 8);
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

void Tile::addHeaderWidget(QWidget *widget)
{
    m_header->insertWidget(m_header->count() - 1, widget);  // 最后一个是关闭按钮，插在它前面
}

void Tile::setContent(QWidget *content)
{
    m_layout->addWidget(content, 1);
}

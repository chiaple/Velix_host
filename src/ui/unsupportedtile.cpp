#include "ui/unsupportedtile.h"

#include <QLabel>

UnsupportedTile::UnsupportedTile(const QString &title, const QString &typeName, const QString &note,
                                 QWidget *parent)
    : Tile(title, parent), m_type(typeName)
{
    auto *label = new QLabel(note.isEmpty() ? tr("此控件已不再支持\n网页控件已停用，工作台控件改由 C++ 插件提供。可关闭此控件。")
                                            : note, this);
    label->setObjectName(QStringLiteral("unsupportedTileNote"));
    label->setProperty("role", "note");
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    setContent(label);
}

bool UnsupportedTile::isRetiredType(const QString &typeName)
{
    return typeName.startsWith(QLatin1String("custom:"));
}

#include "ui/consoletile.h"

#include <QJsonObject>

#include "ui/consolepanel.h"

ConsoleTile::ConsoleTile(const QString &title, ConsolePanel *source, QWidget *parent)
    : Tile(title, parent)
    , m_console(new ConsolePanel(this))
{
    m_console->followConsole(source);
    m_console->setContentsMargins(0, 0, 12, 4);  // 右下角给缩放把手留位置
    setContent(m_console);
}

QJsonObject ConsoleTile::saveSettings() const
{
    return {{"lineEnding", QString::fromLatin1(m_console->lineEnding())}};
}

void ConsoleTile::loadSettings(const QJsonObject &settings)
{
    if (settings.contains("lineEnding"))
        m_console->setLineEnding(settings.value("lineEnding").toString().toLatin1());
}

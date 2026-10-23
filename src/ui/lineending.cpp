#include "ui/lineending.h"

#include <QComboBox>

namespace LineEnding {

void populate(QComboBox *box, const QByteArray &current)
{
    box->addItem(QStringLiteral("\\r\\n"), QByteArray("\r\n"));
    box->addItem(QStringLiteral("\\n"), QByteArray("\n"));
    box->addItem(QObject::tr("不加"), QByteArray());
    box->setToolTip(QObject::tr("命令末尾自动加的换行符"));

    const int index = box->findData(current);
    box->setCurrentIndex(index >= 0 ? index : 0);
}

} // namespace LineEnding

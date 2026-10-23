#include "statuspanel.h"

#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QVBoxLayout>

StatusPanel::StatusPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *readings = new QGroupBox(tr("实时数据"), this);
    auto *form = new QFormLayout(readings);

    // C++11 起可以用 {} 直接写一个列表，for 循环逐个取出
    const QStringList names = {tr("转速"), tr("Iq"), tr("Id"), tr("母线电压"), tr("电角度")};
    for (const QString &name : names) {
        auto *value = new QLabel(QStringLiteral("—"), readings);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        form->addRow(name, value);
    }

    auto *rotor = new QGroupBox(tr("转子角度"), this);
    auto *rotorLayout = new QVBoxLayout(rotor);
    auto *rotorView = new QLabel(tr("转子视图\n（Issue #1）"), rotor);
    rotorView->setAlignment(Qt::AlignCenter);
    rotorView->setFrameShape(QFrame::StyledPanel);
    rotorView->setMinimumSize(200, 200);
    rotorLayout->addWidget(rotorView);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(readings);
    layout->addWidget(rotor);
    layout->addStretch();
}

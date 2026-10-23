#include "statuspanel.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace {

// 一张读数卡片：上面小字写名称，下面大字写数值，数值右边跟单位。
// 外观在 dark.qss 里按 role 属性定义
QFrame *makeReadingCard(const QString &caption, const QString &unit, QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setProperty("role", "card");

    auto *captionLabel = new QLabel(caption, card);
    captionLabel->setProperty("role", "caption");

    auto *valueLabel = new QLabel(QStringLiteral("—"), card);
    valueLabel->setProperty("role", "value");

    auto *unitLabel = new QLabel(unit, card);
    unitLabel->setProperty("role", "unit");

    auto *valueRow = new QHBoxLayout;
    valueRow->setSpacing(4);
    valueRow->addWidget(valueLabel);
    valueRow->addWidget(unitLabel, 0, Qt::AlignBottom);  // 单位和数值底部对齐
    valueRow->addStretch();

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(2);
    layout->addWidget(captionLabel);
    layout->addLayout(valueRow);
    return card;
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "sectionTitle");
    return label;
}

} // namespace

StatusPanel::StatusPanel(QWidget *parent)
    : QWidget(parent)
{
    // 读数卡片两列排；转速最重要，单独占一整行
    auto *grid = new QGridLayout;
    grid->setSpacing(8);
    grid->addWidget(makeReadingCard(tr("转速"), tr("rpm"), this), 0, 0, 1, 2);
    grid->addWidget(makeReadingCard(tr("Iq"), tr("A"), this), 1, 0);
    grid->addWidget(makeReadingCard(tr("Id"), tr("A"), this), 1, 1);
    grid->addWidget(makeReadingCard(tr("母线电压"), tr("V"), this), 2, 0);
    grid->addWidget(makeReadingCard(tr("电角度"), tr("°"), this), 2, 1);

    auto *rotorView = new QLabel(tr("转子视图\n（Issue #1）"), this);
    rotorView->setProperty("role", "placeholder");
    rotorView->setAlignment(Qt::AlignCenter);
    rotorView->setMinimumSize(200, 200);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(makeSectionTitle(tr("实时数据"), this));
    layout->addLayout(grid);
    layout->addSpacing(12);
    layout->addWidget(makeSectionTitle(tr("转子角度"), this));
    layout->addWidget(rotorView);
    layout->addStretch();
}

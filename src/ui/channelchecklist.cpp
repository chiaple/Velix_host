#include "ui/channelchecklist.h"

#include <QListWidget>

#include "data/channelstore.h"

namespace ChannelCheckList {

QListWidget *create(const ChannelStore *store, const QList<int> &checked, QWidget *parent)
{
    auto *list = new QListWidget(parent);
    int count = store->count();
    for (int channel : checked)
        count = qMax(count, channel + 1);  // 还没有数据时也能看到之前选的
    for (int i = 0; i < count; ++i) {
        const QString name = i < store->count() ? store->channel(i).name : QStringLiteral("CH%1").arg(i);
        auto *item = new QListWidgetItem(name, list);
        item->setData(Qt::UserRole, i);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(checked.contains(i) ? Qt::Checked : Qt::Unchecked);
    }
    list->setMinimumHeight(160);
    return list;
}

QList<int> checked(const QListWidget *list)
{
    QList<int> result;
    for (int row = 0; row < list->count(); ++row) {
        const QListWidgetItem *item = list->item(row);
        if (item->checkState() == Qt::Checked)
            result.append(item->data(Qt::UserRole).toInt());
    }
    return result;
}

QList<int> resolve(const ChannelStore *store, const QList<int> &channels)
{
    QList<int> result;
    if (channels.isEmpty()) {
        for (int i = 0; i < store->count(); ++i)
            result.append(i);
        return result;
    }
    for (int channel : channels) {
        if (channel >= 0 && channel < store->count())
            result.append(channel);
    }
    return result;
}

void channelRemoved(QList<int> &channels, int index)
{
    QList<int> kept;
    for (int channel : channels) {
        if (channel != index)
            kept.append(channel > index ? channel - 1 : channel);
    }
    channels = kept;
}

void channelInserted(QList<int> &channels, int index)
{
    for (int &channel : channels) {
        if (channel >= index)
            ++channel;
    }
}

}  // namespace ChannelCheckList

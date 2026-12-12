#pragma once

#include <QStyledItemDelegate>

#include "data/filestore.h"

class QListWidget;
class QListWidgetItem;

// 侧边栏「文件」区和工作台「文件管理器」控件共用的绘制与布局委托：
// 方格视图是缩略图 / 图标卡片，列表视图是一行一项；支持收藏星标、在线云 / 绿勾 / 上传按钮、保存进度、拖放高亮
class FileBrowserDelegate : public QStyledItemDelegate
{
public:
    enum class View { Grid, List };
    // 在线文件的状态：0 不是在线文件，1 没保存到本机(云)，2 已保存(绿色勾)，3 云端已删除、本机改过(上传)
    enum Save { NotOnline = 0, Unsaved = 1, Saved = 2, RemoteGone = 3, Modified = 4 };  // Modified：本机副本改过，可同步到在线位置

    static constexpr int kIdRole = Qt::UserRole;
    static constexpr int kFolderRole = Qt::UserRole + 1;
    static constexpr int kMetaRole = Qt::UserRole + 2;
    static constexpr int kFavoriteRole = Qt::UserRole + 3;
    static constexpr int kPathRole = Qt::UserRole + 4;
    static constexpr int kRemoteRole = Qt::UserRole + 5;
    static constexpr int kMissingRole = Qt::UserRole + 6;
    static constexpr int kSaveRole = Qt::UserRole + 7;
    static constexpr int kProgressRole = Qt::UserRole + 8;
    static constexpr int kOnlineFolderRole = Qt::UserRole + 9;
    static constexpr int kSyncErrorRole = Qt::UserRole + 10;
    static constexpr int kDropTargetRole = Qt::UserRole + 11;
    static constexpr int kTagsRole = Qt::UserRole + 12;  // QStringList，画成一个个小方块
    static constexpr int kLinkedFolderRole = Qt::UserRole + 13;  // 关联本机目录的文件夹：画链接角标
    static constexpr int kFileToolTipRole = Qt::UserRole + 14;
    static constexpr int kSyncStateRole = Qt::UserRole + 15;

    static constexpr int kMinThumb = 88;
    static constexpr int kMaxThumb = 260;
    static constexpr int kListRow = 36;

    explicit FileBrowserDelegate(QObject *parent = nullptr);

    View view = View::Grid;
    int thumb = 132;

    int imageHeight() const { return thumb * 2 / 3; }

    // 列表与方格视图里在线文件动作按钮(云 / 绿色勾 / 上传)的点击与绘制区域
    static QRect saveIconRect(View view, const QRect &itemRect);
    // 切换列表 / 方格视图并重排 QListWidget 布局
    static void applyView(QListWidget *list, FileBrowserDelegate *delegate, View view, int thumb);
    static void setItemTags(QListWidgetItem *item, const QStringList &tags);
    static void setItemSyncState(QListWidgetItem *item, FileEntry::SyncState state);

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

private:
    static void updateFileToolTip(QListWidgetItem *item);
};

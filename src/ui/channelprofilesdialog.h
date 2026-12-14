#pragma once

#include <QDialog>
#include <QMap>

#include "data/channelprofiles.h"

class ChannelStore;
class QLabel;
class QListWidget;
class QTableWidget;

// 「通道方案」窗口：不接板子也能按代号编辑通道名、单位。
// 左边是代号(新建、改名、删除、设为现在用的)，右边是选中代号的每一路：第几路、设备给的名字(参考)、改的名字、单位。
// 「保存」时一次写回 ChannelProfiles；现在用的代号的名字马上套到通道上
class ChannelProfilesDialog : public QDialog
{
    Q_OBJECT

public:
    ChannelProfilesDialog(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent = nullptr);

    // 测试用：改完的结果(还没写回)
    QMap<QString, ChannelProfiles::Profile> editedProfiles() const { return m_edited; }
    QString editedCurrent() const { return m_current; }

    void accept() override;

signals:
    void selectionUpdated();

private:
    void refreshList(const QString &select);
    void loadTable();
    void storeTable();  // 表里改的记回 m_edited
    QString selectedId() const;
    int rowCount() const;  // 表格列几路：现有通道、存过名字的最大一路，取大的(至少 8 路)

    ChannelProfiles *m_profiles;
    ChannelStore *m_store;
    QMap<QString, ChannelProfiles::Profile> m_edited;
    QString m_current;
    QString m_shownId;  // 表格现在显示的是哪个代号
    int m_extraRows = 0;
    QListWidget *m_list;
    QTableWidget *m_table;
    QLabel *m_hint;
};

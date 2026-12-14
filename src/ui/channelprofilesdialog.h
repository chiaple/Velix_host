#pragma once

#include <QDialog>
#include <QMap>

#include "data/channelprofiles.h"

class ChannelStore;
class QLabel;
class QLineEdit;
class QListWidget;
class QTableWidget;
class QSpinBox;

// 模板独立保存每一路的名称和单位。编辑在副本上进行，确认后再应用。
class ChannelProfilesDialog : public QDialog
{
    Q_OBJECT

public:
    ChannelProfilesDialog(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent = nullptr);

    static void createTemplate(ChannelProfiles *profiles, ChannelStore *store, QWidget *parent);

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
    ChannelProfiles *m_profiles;
    ChannelStore *m_store;
    QMap<QString, ChannelProfiles::Profile> m_edited;
    QString m_current;
    bool m_manualSelection = false;
    QString m_shownId;  // 表格现在显示的是哪个代号
    QSpinBox *m_count;
    QListWidget *m_list;
    QTableWidget *m_table;
    QLabel *m_hint;
    QLineEdit *m_deviceIdEdit = nullptr;
};

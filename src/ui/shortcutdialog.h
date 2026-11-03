#pragma once

#include <QDialog>

class QTableWidget;

// 快捷键设置：先只维护动作名 + 按键并保存，实际绑定后续接入。
class ShortcutDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ShortcutDialog(QWidget *parent = nullptr, bool embedded = false);
    void save();

private:
    void load();
    void addRow(const QString &name = {}, const QKeySequence &key = {});
    void removeSelected();

    QTableWidget *m_table = nullptr;
};

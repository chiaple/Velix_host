#pragma once
#include <QDialog>
#include <QList>
#include <QString>
class QLineEdit;
class QListWidget;
class QLabel;
class QPushButton;
struct TileCatalogEntry {
    QString type, title, category, description;
};
class TileCatalogDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TileCatalogDialog(const QList<TileCatalogEntry> &entries, QWidget *parent = nullptr);
    QString selectedType() const;
private:
    void filter();
    void updateSelection();
    void refreshPreviews();
    QList<TileCatalogEntry> m_entries;
    QLineEdit *m_search;
    QListWidget *m_categories;
    QListWidget *m_tiles;
    QLabel *m_description;
    QLabel *m_count;
    QPushButton *m_add;
};

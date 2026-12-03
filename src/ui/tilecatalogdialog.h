#pragma once
#include <QDialog>
#include <QList>
#include <QString>
#include <functional>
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
    void setEntries(const QList<TileCatalogEntry> &entries);
    void setCustomTileActions(std::function<void()> openStudio, std::function<void()> importTile);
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
    QPushButton *m_studioBtn = nullptr;
    QPushButton *m_importBtn = nullptr;
    QPushButton *m_add;
};

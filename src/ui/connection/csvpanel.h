#pragma once

#include "ui/connection/connectionpanel.h"

class CsvSource;
class QLabel;
class QPushButton;

class CsvPanel : public ConnectionPanel
{
    Q_OBJECT
public:
    explicit CsvPanel(QWidget *parent = nullptr);
    QString key() const override { return QStringLiteral("csv"); }
    QString title() const override { return tr("CSV 文件"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
private:
    void setPath(const QString &path);
    CsvSource *m_source;
    QPushButton *m_choose;
    QLabel *m_name;
    QString m_path;
};

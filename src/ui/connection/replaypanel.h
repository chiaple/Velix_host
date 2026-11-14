#pragma once

#include "ui/connection/connectionpanel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class ReplaySource;

// 回放文件：选一个录制的 .vxrec，选倍速，要不要循环
class ReplayPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit ReplayPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("replay"); }
    QString title() const override { return tr("回放文件"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

signals:
    void seekRequested(quint32 timeMs);

private:
    void setPath(const QString &path);

    ReplaySource *m_source;
    QString m_path;
    QLabel *m_name;
    QPushButton *m_choose;
    QComboBox *m_speed;
    QCheckBox *m_loop;
    QComboBox *m_events;
    QPushButton *m_jump;
};

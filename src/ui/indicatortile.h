#pragma once

#include "ui/tile.h"

class ChannelStore;
class QLabel;
namespace Automation { class AutomationStore; }

// 监看一个通道或静态变量，按两个阈值显示正常、警告、故障。
class IndicatorTile : public Tile
{
    Q_OBJECT
public:
    IndicatorTile(const QString &title, ChannelStore *channels, Automation::AutomationStore *automation,
                  QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("indicator"); }
    QSize defaultGridSize() const override { return {55, 20}; }
    QSize minimumGridSize() const override { return {35, 15}; }

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();
    ChannelStore *m_channels;
    Automation::AutomationStore *m_automation;
    QLabel *m_label;
    QString m_channel;
    QString m_variable;
    double m_warning = 70;
    double m_danger = 90;
};

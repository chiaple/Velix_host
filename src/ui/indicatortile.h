#pragma once

#include "ui/tile.h"

class ChannelStore;
class QLabel;
class QTimer;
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
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();
    ChannelStore *m_channels;
    Automation::AutomationStore *m_automation;
    QLabel *m_label;
    QTimer *m_timer = nullptr;
    QString m_channel;
    QString m_variable;
    double m_warning = 70;
    double m_danger = 90;
    // 通道最近的有效值：每次只看上次以后新来的帧，不用每 0.1 秒把整个缓冲区扫一遍
    // (通道一直没有有效值时以前就是这样)。换了通道、数据清空了从头找
    int m_scannedIndex = -1;
    qint64 m_scannedTotal = 0;
    double m_lastValue = 0;
    bool m_hasValue = false;
};

#pragma once

#include "ui/tile.h"

class QLabel;
class QResizeEvent;
class QTimer;
class QWidget;
class ChannelStore;

// 数值显示控件：大字显示某个通道的最新值和单位，每秒刷新 10 次。
// 显示哪个通道、几位小数在 ⚙ 里设置
class ValueTile : public Tile
{
    Q_OBJECT

public:
    ValueTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("value"); }
    QSize defaultGridSize() const override { return {60, 20}; }
    QSize minimumGridSize() const override { return {40, 15}; }

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void resizeEvent(QResizeEvent *event) override;
    void titleSizeChanged(const QSize &size) override;

private:
    void refresh();
    void updateFontSize();

    ChannelStore *m_store;
    int m_channel = 0;   // 通道编号
    int m_decimals = 3;  // 小数位数
    int m_titleHeight = 0;

    QWidget *m_content;
    QLabel *m_value;
    QLabel *m_unit;
    QTimer *m_timer = nullptr;
};

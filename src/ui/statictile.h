#pragma once

#include <QHash>
#include <QStringList>

#include "ui/tile.h"

class QTimer;
class ChannelStore;
class StaticView;

// 静态通道控件：设备用「#VAL 模式=2,故障码=1」发的、变了才发的值，一格一格列出来：
// 名字、值(可以按「0=停机, 1=运行」换成文字)、单位、多久前更新；值变了那一格的边框闪一下，
// 上次连接留下的值是灰色。默认列出所有静态通道，设置里可以只挑几个
class StaticTile : public Tile
{
    Q_OBJECT

public:
    StaticTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("static"); }
    QSize defaultGridSize() const override { return {70, 26}; }
    QSize minimumGridSize() const override { return {30, 14}; }

    // 设置(测试也直接用)
    QStringList channels() const { return m_channels; }  // 空 = 所有静态通道
    void setChannels(const QStringList &channels);
    // 值 → 文字：「0=停机, 1=运行, 2=位置环」(按四舍五入后的整数查；没写到的显示数)
    void setValueLabels(const QString &channel, const QString &labels);
    QString valueText(const QString &channel, float value) const;
    // 现在要显示的静态通道(数据中心里的编号)
    QList<int> shownChannels() const;

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    friend class StaticView;
    void refresh();

    ChannelStore *m_store;
    StaticView *m_view = nullptr;
    QTimer *m_timer = nullptr;
    qint64 m_lastSecond = -1;
    qint64 m_lastUpdatedMs = -1;
    QStringList m_channels;
    QHash<QString, QString> m_labels;  // 通道名 → 「0=停机, 1=运行」
    int m_decimals = -1;               // -1 = 自动(最多 6 位有效数字)
};

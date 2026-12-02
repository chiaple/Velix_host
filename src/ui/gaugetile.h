#pragma once

#include "ui/tile.h"

class ChannelStore;
class GaugeView;
class QTimer;

// 仪表控件：一段 270° 的圆弧，从最小值填到现在的值(颜色跟通道一样)，中间大字显示数值和单位。
// 圆弧会按控件大小铺满：控件够大时一圈都写刻度数字，小到写不下时只在圆弧两头的下方写最小值 / 最大值。
// 可以设一个警戒值：圆弧上超过警戒值的那段标成红色，数值超过时中间的字也变红。
// 通道、量程(最小 / 最大)、警戒值、小数位数在右键「设置…」里改，每秒刷新约 60 次。
// 不显示名字标签(数字下面已经写着通道名)；按住表盘哪里都能拖动
class GaugeTile : public Tile
{
    Q_OBJECT

public:
    GaugeTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("gauge"); }
    QSize defaultGridSize() const override { return {60, 50}; }
    QSize minimumGridSize() const override { return {40, 30}; }

protected:
    bool showsTitle() const override { return false; }    // 数字下面已经写着通道名
    bool canRename() const override { return false; }
    bool isDragAnywhere() const override { return true; }  // 表盘不响应点击，按住哪里都能拖
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();  // 把最新值交给表盘

    ChannelStore *m_store;
    GaugeView *m_view;
    QTimer *m_timer = nullptr;
};

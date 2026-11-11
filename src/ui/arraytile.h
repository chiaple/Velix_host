#pragma once

#include "ui/tile.h"

class ChannelStore;
class ArrayView;

// 阵列图：一组通道按顺序排成 行 × 列 的格子，灰度表示大小(越白越大)。
// 8×8 ToF 测距、触摸矩阵、温度阵列、电池模组每节电芯这类「一次一整张」的数据，设备按通道顺序发就行。
// 右键「把现在的存为参考」：拿一块好板子 / 正常状态存一份，之后左边是参考、右边是实时，
// 跟参考差得多(超过阈值)的格子标成强调色，下面一排柱子是每格的偏差，底下写几格超出。参考存进布局。
// 「插值」可以把每格再分成 2×2 ~ 4×4 小格，按相邻格子估出中间的值，显示成平滑的场(像红外热像仪)。
// 右键「设置…」：起始通道、行数、列数、量程(默认自动)、阈值、插值。
// 起始通道和行列数会自动识别(ArrayGrid::detect：T1-1 … T6-8、Z0 … Z63 这种通道名)：新放上来、还没在设置里
// 点过「确定」时，通道一变就重新认一次；设置里有「自动识别」按钮随时再认。点过「确定」或模板写好了就不再自动改
class ArrayTile : public Tile
{
    Q_OBJECT

public:
    ArrayTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("array"); }
    QSize defaultGridSize() const override { return {120, 60}; }
    QSize minimumGridSize() const override { return {40, 24}; }

protected:
    void fillContextMenu(QMenu *menu) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    bool autoDetect();  // 按通道名认出阵列，认出来就填好起始通道和行列数(参考对不上了会清掉)。返回认没认出来

    ChannelStore *m_store;
    ArrayView *m_view;
    bool m_auto = true;  // 还没手动设置过：通道变了就自动识别
};

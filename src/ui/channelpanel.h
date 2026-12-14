#pragma once

#include <QPointer>
#include <QWidget>

#include <functional>

class ChannelProfiles;
class ChannelStore;
class FunctionManager;
class QMenu;
class QToolButton;
class QTimer;
class ChannelListModel;
class TimeWindow;

// 通道列表(侧边栏的「通道」标签)：颜色、名称、实时数值、单位。
// 哪个波形图显示哪些通道，在各个图右键菜单的"通道"里选
class ChannelPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChannelPanel(ChannelStore *store, FunctionManager *functions, QWidget *parent = nullptr);

    // 现在选中的通道(数据中心里的编号，隐藏的行不算)
    QList<int> selectedChannels() const;
    // 通道方案(设备发 #ID 代号)：右键菜单里能看当前代号、手动换代号、删掉不要的
    void setChannelProfiles(ChannelProfiles *profiles);
    QToolButton *templateButton() const;
    void updateTemplateButton();
    // 共用的时间窗口：设了 Δt 时列表里多一行只读的「帧间隔」
    void setTimeWindow(TimeWindow *window);

signals:
    // 右键「添加到波形」：menu 是空的子菜单，接收方(工作台)往里面填目标波形。必须直接连接(同一线程，马上填好)
    void waveformMenuRequested(QMenu *menu, const QList<int> &channels);
    void channelSendRequested(int channelIndex);
    void writeValueRequested(int channelIndex);  // 右键「写入值…」(可写的 Modbus 测点)
    void countChanged(int count);  // 通道数变了，侧边栏写到标签上

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

public:
    // 这个通道能不能「写入值…」(主窗口按当前连接判断：已连接 Modbus、通道是线圈或保持寄存器)
    void setCanWriteValue(std::function<bool(int)> canWrite) { m_canWriteValue = std::move(canWrite); }

private:
    std::function<bool(int)> m_canWriteValue;
    std::function<QList<int>()> m_selectedChannels;
    ChannelStore *m_store = nullptr;
    ChannelProfiles *m_profiles = nullptr;
    QPointer<QToolButton> m_templateButton;
    void populateTemplates(QMenu *menu, ChannelStore *store);
    ChannelListModel *m_model = nullptr;
    QTimer *m_refreshTimer = nullptr;
};

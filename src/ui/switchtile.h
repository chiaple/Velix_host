#pragma once

#include "ui/tile.h"

class ChannelStore;
class QLabel;
class SwitchView;

// 开关控件：像手机设置里的拨动开关，拨到「开」发一条命令，拨到「关」发另一条(比如 "MOTOR ON" / "MOTOR OFF")。
// 文字、两条命令、行尾在右键「设置…」里改；两条命令都没设置时，点开关会直接打开设置。
//
// 开关显示的状态有两种来源：
//   - 默认：点一下就切换(跟墙上的开关一样，上位机自己记着现在是开还是关)
//   - 跟着通道走：设备把真实状态当一路通道发回来(0 = 关，1 = 开)，开关只显示设备说的状态。
//     点一下只发命令，等设备回报了才变，设备没收到命令时开关不会骗人地翻过去
class SwitchTile : public Tile
{
    Q_OBJECT

public:
    bool operate(const QJsonValue &value, QString *error) override;
    SwitchTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("switch"); }
    QSize defaultGridSize() const override { return {50, 16}; }
    QSize minimumGridSize() const override { return {30, 12}; }

protected:
    ChromeMode defaultTitleMode() const override { return ChromeMode::Hover; }  // 开关旁边本来就写着字，名字移上来才出现

    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void press();
    void refreshText();
    void refreshFromChannel();  // 跟着通道走时：按通道最新值设置开关

    ChannelStore *m_store;
    SwitchView *m_switch;
    QLabel *m_label;

    QString m_text;
    QString m_onCommand;
    QString m_offCommand;
    QByteArray m_lineEnding = "\r\n";
    int m_feedbackChannel = -1;  // 状态跟着哪个通道走；-1 = 不跟，点了就切换
};

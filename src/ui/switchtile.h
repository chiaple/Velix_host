#pragma once

#include "ui/tile.h"

class ChannelStore;
namespace Automation {
class AutomationStore;
struct Rule;
}
class QLabel;
class SwitchView;

// 开关控件：像手机设置里的拨动开关，拨到「开」发一条命令，拨到「关」发另一条(比如 "MOTOR ON" / "MOTOR OFF")。
// 文字、两条命令、行尾在右键「设置…」里改；两条命令都没设置时，点开关会直接打开设置。
//
// 也可以直接绑定一条自动化「触发规则」：拨动开关启用 / 停用该规则，并与侧边栏「自动化」里的规则开关双向实时同步。
//
// 开关显示的状态有三种来源(自定义动作模式)：
//   - 默认：点一下就切换(跟墙上的开关一样，上位机自己记着现在是开还是关)
//   - 跟着通道走：设备把真实状态当一路通道发回来(0 = 关，1 = 开)，开关只显示设备说的状态。
//     点一下只发命令，等设备回报了才变，设备没收到命令时开关不会骗人地翻过去
//   - 跟着流程走：「开」运行的流程(没设就看「关」停止的流程)正在运行时显示开，结束了自动回到关
//
// 开、关两边的动作各自选：发送命令 / 运行流程 / 停止流程(指定的或者正在运行的任意流程) / 不动作，
// 比如「开 = 运行正弦扫描流程，关 = 停止它」，或者「开 = 发 MOTOR ON，关 = 运行减速停机流程」
class SwitchTile : public Tile
{
    Q_OBJECT

public:
    bool operate(const QJsonValue &value, QString *error) override;
    bool isOn() const;
    SwitchTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);
    void setAutomationStore(Automation::AutomationStore *store);
    void setRunningFlowId(const QString &id);  // 正在运行的最外层流程编号，空 = 没有流程在运行

    // 一边(开 / 关)的动作
    struct Action {
        QString kind = QStringLiteral("command");  // command | flow | stopFlow | none
        QString command;
        QString flowId;  // flow：要运行的；stopFlow：要停止的，空 = 停止正在运行的任意流程
    };

signals:
    void flowRequested(const QString &flowId);
    void flowStopRequested(const QString &flowId);  // 空 = 停止正在运行的任意流程

public:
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
    bool perform(bool on, QString *error);  // 执行开或关那一边的动作
    const Automation::Rule *boundRule() const;
    QString followedFlow() const;            // 跟着流程走时看的流程编号
    void refreshFromRule();
    void refreshFromFlow();
    void refreshText();
    void refreshFromChannel();  // 跟着通道走时：按通道最新值设置开关

    ChannelStore *m_store;
    SwitchView *m_switch;
    QLabel *m_label;

    QString m_text;
    Automation::AutomationStore *m_automation = nullptr;
    QString m_ruleId;           // 非空：直接控制该触发规则的启用 / 停用，并与侧边栏双向同步
    Action m_on;
    Action m_off;
    QString m_runningFlowId;
    bool m_followFlow = false;  // 状态跟着流程走(见上面)；跟通道优先
    QByteArray m_lineEnding = "\r\n";
    int m_feedbackChannel = -1;  // 状态跟着哪个通道走；-1 = 不跟，点了就切换
};

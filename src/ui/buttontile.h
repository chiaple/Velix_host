#pragma once

#include <QColor>

#include "ui/tile.h"

class QPushButton;
class FlowRunningRing;
struct Command;
class CommandStore;
namespace Automation { class AutomationStore; }

// 按钮控件：点一下发一条命令给设备，比如 "STOP"。
// 按钮文字、命令、行尾在右键「设置…」里改；还没设置命令时，点按钮会直接打开设置。
// 也可以绑定侧边栏「指令」里的一条：只记指令编号，侧边栏里改了指令，按钮发的跟着变(跟滑条一样)
// 不显示名字标签(按钮上本来就写着字)；按住按钮拖动就能移动控件，拖过了松手不发命令
class ButtonTile : public Tile
{
    Q_OBJECT

public:
    bool operate(const QJsonValue &value, QString *error) override;
    // commands：侧边栏的指令，可以是空指针(那就只能自己填命令)
    explicit ButtonTile(const QString &title, CommandStore *commands = nullptr, QWidget *parent = nullptr);
    void setAutomationStore(Automation::AutomationStore *store);
    // 正在运行的最外层流程编号(空 = 没有流程在运行)，主窗口经工作台转进来：
    // 绑定的流程正在运行时按钮加粗边框，「运行中再次点击」设为停止时点一下停止它
    void setRunningFlowId(const QString &id);

    QString typeName() const override { return QStringLiteral("button"); }
    QSize defaultGridSize() const override { return {60, 20}; }
    QSize minimumGridSize() const override { return {30, 15}; }

signals:
    void flowRequested(const QString &flowId);
    void flowStopRequested(const QString &flowId);

protected:
    // 按钮上本来就写着字，名称默认不显示(按钮上的字在「设置…」里改，跟名称是两回事)
    ChromeMode defaultTitleMode() const override { return ChromeMode::Never; }

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void openSettings() override;

private:
    void press();
    bool hasAction() const;
    bool flowRunning() const { return !m_flowId.isEmpty() && m_flowId == m_runningFlowId; }
    void finishPress();
    void sendReleaseCommand();
    void refreshButton();
    const Command *boundCommand() const;  // 绑定的指令；没绑定或者已经删掉了返回空指针
    QString displayLabel() const;         // 按钮上显示的字

    QPushButton *m_button;
    FlowRunningRing *m_ring = nullptr;  // 绑定的流程运行中：沿边框流动的光带
    CommandStore *m_commands;
    Automation::AutomationStore *m_automation = nullptr;
    QString m_flowId;
    QString m_runningFlowId;
    QString m_whileRunning = QStringLiteral("stop");  // 流程运行中再次点击："stop" 停止流程，"ignore" 不响应
    QString m_label;      // 空 = 绑定了指令时显示指令的名字，没绑定时显示「按钮」
    QString m_tone = QStringLiteral("default");  // default | success | warning | danger | custom
    QColor m_color;  // tone 为 custom 时用户选的颜色
    QString m_commandId;  // 绑定的指令编号(Command::id)；空 = 用下面自己填的命令
    QString m_command;
    QByteArray m_lineEnding = "\r\n";
    QString m_trigger = QStringLiteral("release");
    QString m_releaseCommandId;
    QString m_releaseCommand;
    QByteArray m_releaseEnding = "\r\n";
    bool m_pressActive = false;
};

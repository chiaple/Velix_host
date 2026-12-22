#pragma once

#include "ui/tile.h"

struct Command;
class CommandStore;
class ChannelStore;
struct ModbusConfig;
class QDoubleSpinBox;
class QAbstractSlider;
class QBoxLayout;
class QTimer;
class QVariantAnimation;
namespace Automation { class AutomationStore; class ProfileStore; }

// 滑条控件：一根滑条配一个数值框，拖滑条或者在框里输入数，把值填进命令发给设备，
// 比如命令写 "SPEED ${value}"，拖到 1500 就发 "SPEED 1500"。
// 最小值、最大值、步长、小数位数、命令、行尾在右键「设置…」里改。
// 命令可以自己填，也可以绑定侧边栏「指令」里的一条(在指令里写 ${value})：
// 绑定记的是指令的编号，在侧边栏里改了指令的名字、内容、行尾，滑条发的跟着变。
//
// 什么时候发：默认拖动时不发、松手才发一次，免得一路发几百条把设备串口塞满；
// 设置里可选仅拖动发送、仅松开发送，或拖动和松开都发送；拖动最多每 100 ms 一条。
// 键盘方向键、滚轮(先点一下滑条才能用，免得鼠标路过误碰)、数值框里回车改的值，最多每 100 ms 发一条
class SliderTile : public Tile
{
    Q_OBJECT

public:
    bool operate(const QJsonValue &value, QString *error) override;
    // commands：侧边栏的指令，可以是空指针(那就只能自己填命令)
    explicit SliderTile(const QString &title, CommandStore *commands, QWidget *parent = nullptr);
    void setAutomationStore(Automation::AutomationStore *store, const Automation::ProfileStore *profiles = nullptr);

    void setFeedbackStore(const ChannelStore *store) { m_feedbackStore = store; }
    const QString &feedbackChannel() const { return m_feedbackChannel; }
    void syncCommand(const QByteArray &data, const ModbusConfig *modbus = nullptr);
    void syncValue(const QString &text);
    bool syncDisplayValue(double value); // 镜像回显，绝不触发设备命令或写共享变量

signals:
    void userValueEdited(double value);

public:

    QString typeName() const override { return QStringLiteral("slider"); }
    QSize defaultGridSize() const override { return {80, 16}; }
    QSize minimumGridSize() const override { return {50, 16}; }  // 名字一行 + 滑条一行；再窄滑条就被数值框挤没了

protected:
    // 给旋钮控件(KnobTile)用：同一套取值、发送、绑定逻辑，只是把滑条换成别的可拖的东西。
    // slider：QSlider、旋钮都是 QAbstractSlider 的子类，信号和取值方式一样。
    // stacked：true = 数值框放在它下面(旋钮)，false = 放在它右边(滑条)
    SliderTile(const QString &title, CommandStore *commands, QAbstractSlider *slider, bool stacked, QWidget *parent);
    // 设置窗口的标题
    virtual QString settingsTitle() const;

    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    // 名字放在左上角，滑条和数值框排在名字下面、占满整个宽度。
    // 名字一直显示，用的是上面本来空着的地方，不占滑条的宽度
    QPoint titlePosition(const QSize &titleSize) const override;
    void titleSizeChanged(const QSize &titleSize) override;
    bool eventFilter(QObject *watched, QEvent *event) override;  // 没点过的滑条不吃滚轮

private:
    void applyRange();             // 按最小值、最大值、步长、小数位数设置滑条和数值框
    // 滑条和数值框一起改，不触发发送。animate：外部改值(AI 操作、流程改了绑定的变量)时，
    // 显示从旧值平滑滑过去(值本身马上就是新的，发送不受影响)；用户一碰滑条或数值框就停下
    void setValue(double value, bool animate = false, bool animateBox = true);
    void showValue(double value, bool updateBox = true);  // 只改显示(滑条位置，以及可选的数值框)
    void stopValueAnimation();
    void sliderMoved(int position);
    void valueEdited(double value);
    void clearMissingVariable();
    void refreshShared();
    void scheduleSend();           // 100 ms 后发(已经在等了就不重新计时)，连续变化时最多每 100 ms 发一条
    void sendValue(bool force = false);  // 把现在的值填进命令发出去；force：值没变也发
    QString valueText() const;     // 现在的值按小数位数写成文字，填进命令的就是它
    void refreshToolTip();         // 鼠标停在滑条上显示会发什么命令(还没设置命令时显示怎么设置)
    static QString noCommandHint();
    // 绑定的那条指令；没绑定、或者绑定的指令在侧边栏里删掉了，返回空指针
    const Command *boundCommand() const;
    bool hasTarget() const;        // 有东西可发：绑定的指令还在，或者自己填了命令
    // 把值填进去，得出要发的字节。出错(绑定的指令删了、十六进制写错)返回空，原因写进 error
    QByteArray payloadFor(const QString &value, QString *error) const;

    // 滑条只认整数：位置 0, 1, 2… 对应 最小值, 最小值 + 步长, 最小值 + 2 × 步长…
    int positionOf(double value) const;
    double valueAt(int position) const;

    QBoxLayout *m_row;
    QAbstractSlider *m_slider;
    QDoubleSpinBox *m_box;
    QTimer *m_sendTimer;  // 攒一下再发：100 ms 内的多次变化只发最后一个值
    const ChannelStore *m_feedbackStore = nullptr;
    QString m_feedbackChannel;
    CommandStore *m_commands;
    Automation::AutomationStore *m_automation = nullptr;
    const Automation::ProfileStore *m_profiles = nullptr;
    QString m_variableName;

    double m_minimum = 0;
    double m_maximum = 100;
    double m_step = 1;
    int m_decimals = 0;
    QString m_commandId;  // 绑定的指令编号(Command::id)；空 = 用下面自己填的命令
    QString m_command;
    QByteArray m_lineEnding = "\r\n";
    bool m_sendWhileDragging = false;
    bool m_sendOnRelease = true;
    bool m_explicitTrigger = false; // 旧布局继续沿用原来的最终值去重行为

    double m_value = 0;
    double m_shownValue = 0;  // 滑条、数值框现在显示的值(过渡动画途中跟 m_value 不一样)
    QVariantAnimation *m_valueAnimation = nullptr;
    bool m_animateBox = true;
    QString m_lastSent;  // 上次发出去的值(按小数位数写成的文字)，没变就不重复发；空 = 还没发过
};

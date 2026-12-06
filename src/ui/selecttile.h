#pragma once

#include <QList>

#include "ui/tile.h"

class ChannelStore;
namespace Automation { class AutomationStore; }
class QComboBox;
class QLabel;
class QTimer;

// 模式选择控件：一个下拉框，每一项对应一条命令，选哪项就发哪条(比如「速度环」发 "MODE 1"、「位置环」发 "MODE 2")。
// 选项(数值、文字、命令)、行尾在右键「设置…」里改；一项都没有时，点下拉框直接打开设置。
//
// 跟开关控件一样，显示的是哪一项有两种来源：
//   - 默认：选了就停在那一项(上位机自己记着，重启后还在，但不会重新发命令)
//   - 跟着通道走：设备把当前模式当一路通道发回来，下拉框显示数值对得上的那一项；
//     选了只发命令，等设备回报了才变
//
// 还可以绑定一个变量(跟滑条一样，绑定了就是共享的)：选中时把这一项的文字或数值写进变量，流程读得到；
// 流程改了变量，下拉框也跟着显示对得上的那一项。这样下拉框可以当流程的参数(比如启动模式)
class SelectTile : public Tile
{
    Q_OBJECT

public:
    bool operate(const QJsonValue &value, QString *error) override;
    struct Option
    {
        qint64 value = 0;  // 跟着通道走时：通道的值四舍五入后等于它，就显示这一项
        QString text;      // 下拉框里显示的字
        QString command;   // 选中时发的命令(空 = 只切换不发)
    };

    SelectTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);
    void setAutomationStore(Automation::AutomationStore *store);

    QString typeName() const override { return QStringLiteral("select"); }
    QSize defaultGridSize() const override { return {60, 16}; }
    QSize minimumGridSize() const override { return {36, 12}; }

protected:
    ChromeMode defaultTitleMode() const override { return ChromeMode::Hover; }  // 下拉框旁边本来就写着字，名字移上来才出现

    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    bool eventFilter(QObject *watched, QEvent *event) override;  // 滚轮不换项(会误发命令)；没选项时点一下打开设置

private:
    void rebuild();             // 按 m_options 重新填下拉框
    void show(int index);       // 下拉框显示第 index 项，不发命令
    void activated(int index);  // 用户选了第 index 项
    void refreshFromChannel();
    void refreshFromVariable();                       // 绑定的变量被流程改了：显示对得上的那一项
    QString variableValue(const Option &option) const;  // 选中这一项时写进变量的值

    ChannelStore *m_store;
    QComboBox *m_box;
    QLabel *m_label;
    QTimer *m_timer = nullptr;

    QString m_text;
    QList<Option> m_options;
    QByteArray m_lineEnding = "\r\n";
    int m_feedbackChannel = -1;  // 显示哪一项跟着哪个通道走；-1 = 不跟，选了就停在那
    int m_current = -1;          // 现在显示第几项；-1 = 还没选过
    Automation::AutomationStore *m_automation = nullptr;
    QString m_variableName;                          // 绑定的变量；空 = 不绑定
    QString m_variableSource = QStringLiteral("text");  // 写进变量的是选项的 "text"(文字)还是 "value"(数值)
};

#pragma once

#include "ui/tile.h"

class QLineEdit;
class CommandStore;
class ChannelStore;
struct ModbusConfig;
class FileStore;
namespace Automation { class AutomationStore; class ProfileStore; }

// 输入一个共享变量的值：数字、文字(型号、固件标签这类)都行，按回车或离开输入框生效。
// 是数字时 ↑ / ↓ 按最后一位微调。改了可以顺带发一条带 ${value} 的指令
class NumberTile : public Tile
{
    Q_OBJECT
public:
    NumberTile(const QString &title, Automation::AutomationStore *store, CommandStore *commands,
               QWidget *parent = nullptr);
    // 变量不在当前方案里时，按它找变量在哪个方案(提示「属于方案「ac2」」)
    void setProfileStore(const Automation::ProfileStore *profiles);
    // 打字时联想文件区里的标签和文件名(跟侧边栏「自动化」的变量框一样)
    void setFileStore(const FileStore *files);
    void setFeedbackStore(const ChannelStore *store) { m_feedbackStore = store; }
    const QString &feedbackChannel() const { return m_feedbackChannel; }
    void syncCommand(const QByteArray &data, const ModbusConfig *modbus = nullptr);
    void syncValue(const QString &text);

    bool operate(const QJsonValue &value, QString *error) override;
    QString typeName() const override { return QStringLiteral("number"); }
    QSize defaultGridSize() const override { return {55, 18}; }
    QSize minimumGridSize() const override { return {35, 15}; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    QString titleText() const override;

private:
    void refresh();
    void refreshCompleter();
    QString unavailableReason(QString *tip) const;
    void commit(const QString &text);
    void sendValue(const QString &text);
    Automation::AutomationStore *m_store;
    const Automation::ProfileStore *m_profiles = nullptr;
    const FileStore *m_files = nullptr;
    const ChannelStore *m_feedbackStore = nullptr;
    QString m_feedbackChannel;
    CommandStore *m_commands;
    QLineEdit *m_edit;
    QString m_variable;
    QString m_commandId;
};

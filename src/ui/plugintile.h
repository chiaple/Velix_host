#pragma once

#include "ui/tile.h"

#include <QJsonObject>
#include <QMap>

class ChannelStore;
class CommandStore;
class FileStore;
class QTimer;
namespace Automation { class AutomationStore; }
class TimeWindow;
class VelixTilePlugin;
class VelixTileWidget;
class PluginHost;

// 插件做的控件：标题栏、拖动、关闭这些跟内置控件一样，里面放插件的 VelixTileWidget。
// 存进布局的类型是「plugin:插件的类型名」，设置交给插件自己存。
// 第 2 版起的插件还会收到数据通知(见 VelixTileWidget)：新数据由这里合并后发(约 60 次 / 秒)，
// 收到的文字、字节、连接状态由工作台转进来
class PluginTile : public Tile
{
    Q_OBJECT

public:
    PluginTile(const QString &title, VelixTilePlugin *plugin, ChannelStore *store, TimeWindow *window = nullptr,
               QWidget *parent = nullptr);
    ~PluginTile() override;

    static QString typePrefix() { return QStringLiteral("plugin:"); }
    QString typeName() const override;
    QSize defaultGridSize() const override;
    QSize minimumGridSize() const override;
    VelixTileWidget *pluginWidget() const { return m_widget; }
    // 插件是第 2 版以上：会收到通知
    bool receivesNotifications() const;
    bool hasSettingsForm() const;  // 插件列了标准设置表单的设置项

    // 工作台转进来的(见 Workspace::createTile)
    void setConnectionState(const QJsonObject &state);
    void deliverText(const QString &line);
    void deliverBytes(const QByteArray &data);
    // 看一眼有没有新数据，有就通知插件。平时由定时器调，测试直接调
    void checkNewFrames();

    // 第 3 版：指令、变量和流程、文件区(工作台建控件时接上)。fileFolder 是 saveFile 存文件的文件夹
    void setServices(CommandStore *commands, Automation::AutomationStore *automation, FileStore *files,
                     const QString &fileFolder);
    void setRunningFlow(const QString &name);  // 流程开始 / 结束(主窗口经工作台转进来)
    bool usesVersion3() const;
    bool wantsFrames() const { return m_wantsFrames; }
    void deliverDisplayFrame();  // 刷新节拍到了(定时器调，测试直接调)

signals:
    void flowRequested(const QString &flowId);
    void flowStopRequested();
    void messageRequested(const QString &text, bool error);
    void logRequested(const QString &text);

protected:
    ChromeMode defaultTitleMode() const override;
    bool titleModeConfigurable() const override;
    void chromeOpacityChanged(double opacity) override;
    void titleChanged(const QString &title) override;
    void fillContextMenu(QMenu *menu) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    VelixTilePlugin *m_plugin;
    PluginHost *m_host;
    VelixTileWidget *m_widget;
    friend class PluginHost;
    ChannelStore *m_store;
    TimeWindow *m_window;
    QTimer *m_frameTimer = nullptr;
    qint64 m_seenFrames = 0;
    bool m_connected = false;
    QString m_connectionDescription;

    void notifyVariableChanges();
    void updateFrameTimer();
    CommandStore *m_commands = nullptr;
    Automation::AutomationStore *m_automation = nullptr;
    FileStore *m_files = nullptr;
    QString m_fileFolder;
    QString m_runningFlow;
    QMap<QString, QString> m_variableValues;  // 上次通知时的值：比较出哪些变了
    bool m_wantsFrames = false;
    QTimer *m_displayTimer = nullptr;
};

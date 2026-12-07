#pragma once

#include "ui/tile.h"

#include <QSet>
#include <functional>

class ElidedLabel;
class FileStore;
class QLabel;
class QPushButton;
class QTimer;
namespace Automation { class AutomationStore; }

// 工作台上的流程状态：跟侧边栏「自动化」上面那张状态卡片一样，显示运行中 / 空闲、当前步骤、
// 在等什么、上次结果，运行中可以停止；同时同步显示流程里传输文件的缺失警告，不用展开侧边栏也能看到。
// 设置里可以只看某一个流程：这时空闲时有「运行」按钮，结果、文件警告和停止也只管这个流程
class FlowStatusTile : public Tile
{
    Q_OBJECT
public:
    FlowStatusTile(const QString &title, Automation::AutomationStore *store,
                   const FileStore *files = nullptr, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("flowstatus"); }
    QSize defaultGridSize() const override { return {60, 24}; }
    QSize minimumGridSize() const override { return {40, 16}; }
    // 名称(方案名)写在第一行里，跟状态并排，不再压一个名称标签在左上角
    ChromeMode defaultTitleMode() const override { return ChromeMode::Never; }
    // 没有名称标签可按：文字部分按住哪里都能拖(运行 / 停止按钮自己接点击，不受影响)
    bool isDragAnywhere() const override { return true; }

    // 主窗口经工作台转来：正在运行的流程(没在运行是空的)、当前位置、运行结束的结果
    void setRunningFlow(const QString &flowId);
    void setPath(const QString &path);
    void setResult(const QString &flowId, const QString &text, bool success);
    // 「等「OK」· 已等 1.2 s / 5 s」这一行从哪取(运行中每 0.2 秒取一次)
    // 当前自动化方案的名字：名称标签默认显示它
    void setProfileName(const QString &name);
    void setMonitorSource(std::function<QString()> source) { m_monitorSource = std::move(source); }

signals:
    void flowRequested(const QString &flowId);
    void flowStopRequested(const QString &flowId);  // 空 = 正在运行的任意流程

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    QString titleText() const override;
    void titleChanged(const QString &) override { updateHeader(); }

private:
    bool watching() const;  // 正在运行的是这个控件要看的流程
    QString flowName(const QString &id) const;
    void refresh();
    void rebuildTransferVars();
    void updateFileProblems();
    void updateMonitor();
    void updateHeader();
    QString headerText() const;

    Automation::AutomationStore *m_store;
    const FileStore *m_files;
    QSet<QString> m_transferVars;  // 传输步骤用到的变量名：只有这些共享变量变化时才重查磁盘
    QString m_flowId;              // 只看这个流程；空 = 所有流程
    QString m_runningFlowId;
    QString m_path;
    QString m_profileName;
    QString m_resultText;
    bool m_resultSuccess = false;
    std::function<QString()> m_monitorSource;

    ElidedLabel *m_header;
    QLabel *m_state;
    QLabel *m_pathLabel;
    QLabel *m_monitor;
    QLabel *m_result;
    QLabel *m_problem;
    QPushButton *m_run;
    QPushButton *m_stop;
    QTimer *m_timer;
};

#pragma once

#include <QColor>
#include <QDialog>

#include <memory>

#include "data/functiondefinition.h"

class ChannelStore;
class FunctionScript;
class QTimer;
class FunctionManager;
class VirtualChannelGraphEditor;
class QComboBox;
class QSpinBox;
class QFormLayout;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QLabel;
class QWidget;

// 新建 / 编辑 function：界面上只有这一个入口。两种类型：
//   内置运算：图形编辑器(信号源 → 处理步骤 → 条件分支)，一路输出
//   C++ 插件：选已安装的信号处理插件，填参数(JSON)、输入通道、输出通道
// 以前用脚本 / 公式写的(已停用)打开时显示原代码，改成上面两种之一再保存
class FunctionDialog : public QDialog
{
    Q_OBJECT

public:
    // index = -1 新建；否则编辑第 index 个 function
    FunctionDialog(ChannelStore *store, FunctionManager *functions, int index = -1, QWidget *parent = nullptr);
    ~FunctionDialog() override;

private:
    QWidget *buildPluginPage();
    QWidget *buildTrial();
    void addInputRow(const QString &text = {});
    void addOutputRow(const QString &name = {}, const QString &unit = {});
    void refreshPlugins();
    void updateKind();
    void showError(const QString &error);
    // 运行方式：内置运算按信号源定(实际通道 = 跟随输入，其他 = 持续生成)；插件由用户选
    void updateRunMode();
    // 按窗口里填的拼出定义(保存、检查、测试共用)
    bool buildDefinition(FunctionDefinition *def, QString *error) const;
    bool save(QString *error);
    void changed();             // 改了任何一项：稍后检查一次、刷新测试的输入
    void checkDefinition();
    void refreshTrialInputs();
    void runTrial();
    void resetTrial();
    bool removeTarget(QString *error);
    FunctionDefinition::Kind currentKind() const;

    ChannelStore *m_store;
    FunctionManager *m_functions;
    int m_index;
    QColor m_color;

    QFormLayout *m_form = nullptr;
    QLineEdit *m_name = nullptr;
    QComboBox *m_kind = nullptr;
    QLineEdit *m_unit = nullptr;
    QComboBox *m_runMode = nullptr;
    QLabel *m_runModeText = nullptr;
    QLabel *m_runModeHint = nullptr;
    QWidget *m_runModeRow = nullptr;
    QWidget *m_paceRow = nullptr;       // 计算频率(只有跟随输入时显示)
    QComboBox *m_pace = nullptr;        // 每一帧 / 每隔几帧 / 每隔一段时间
    QSpinBox *m_paceValue = nullptr;    // 几帧，或者多少毫秒
    QSpinBox *m_sampleRate = nullptr;   // 插件持续生成时的采样率(内置运算在图形里设)
    int m_manualRunMode = 0;            // 插件选的运行方式(下拉框的下标)
    QStackedWidget *m_pages = nullptr;
    VirtualChannelGraphEditor *m_graph = nullptr;
    QComboBox *m_plugin = nullptr;
    QLabel *m_pluginHint = nullptr;
    QPlainTextEdit *m_pluginParams = nullptr;
    QTableWidget *m_inputs = nullptr;
    QTableWidget *m_outputs = nullptr;
    QLabel *m_check = nullptr;           // 检查结果
    QTimer *m_checkTimer = nullptr;
    QTableWidget *m_trialInputs = nullptr;
    QLabel *m_trialResult = nullptr;
    std::unique_ptr<FunctionScript> m_trialScript;
    QString m_trialKey;  // 编好的「测试」对应的定义；变了就重新编
    int m_trialRuns = 0;
    QLabel *m_error = nullptr;
};

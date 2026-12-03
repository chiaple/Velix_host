#pragma once

#include <QColor>
#include <QDialog>

#include <memory>

#include "data/functiondefinition.h"

class ChannelStore;
class CodeEditor;
class FunctionScript;
class ScriptWatchdog;
class QTimer;
class FunctionManager;
class VirtualChannelGraphEditor;
class QComboBox;
class QSpinBox;
class QFormLayout;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QLabel;
class QWidget;

// 新建 / 编辑 function：界面上只有这一个入口。
// 默认一路输出(名称、单位、图形 / 代码，脚本返回一个数)；点「＋ 多路输出」后显示输出表，
// 脚本返回 {key: 值}，每个 key 一个通道。
class FunctionDialog : public QDialog
{
    Q_OBJECT

public:
    // index = -1 新建；否则编辑第 index 个 function
    FunctionDialog(ChannelStore *store, FunctionManager *functions, int index = -1, QWidget *parent = nullptr);
    ~FunctionDialog() override;

    // 「示例」菜单里的代码：标题、代码、输出(一路时只有一个)
    struct Example
    {
        QString title;
        QString code;
        QList<FunctionOutput> outputs;
    };
    static QList<Example> examples();
    // 扩展提供的 function(#9)：列在「示例」菜单下面
    static void setExtensionExamples(const QList<Example> &examples);
    static QList<Example> extensionExamples();
    void applyExample(const Example &example);

private:
    void addOutputRow(const QString &key = {}, const QString &name = {}, const QString &unit = {});
    void setMultiOutput(bool multi);
    void showError(const QString &error);
    // 运行方式：图形生成的代码按信号源定(实际通道 = 跟随输入，其他 = 持续生成)，下拉框灰掉；
    // 手写代码 / 多路输出由用户选，默认跟随输入
    void updateRunMode();
    // 按窗口里填的拼出定义(保存、语法检查、试一下共用)
    bool buildDefinition(FunctionDefinition *def, QString *error) const;
    bool save(QString *error);
    QWidget *buildCodePage();
    void checkCode();        // 写代码时(停手 400 ms)编译一下，标出语法错误
    void refreshTrialInputs();  // 按代码里的 ctx.value("…") 列输入
    void runTrial();
    void resetTrial();
    bool removeTarget(QString *error);
    bool graphAvailable() const;

    ChannelStore *m_store;
    FunctionManager *m_functions;
    int m_index;
    bool m_multi = false;
    bool m_syncing = false;
    QColor m_color;

    QFormLayout *m_form = nullptr;
    QLineEdit *m_name = nullptr;
    QLineEdit *m_unit = nullptr;
    QWidget *m_unitRow = nullptr;  // 单位输入框 + 「＋ 多路输出」
    QComboBox *m_runMode = nullptr;
    QLabel *m_runModeText = nullptr;
    QLabel *m_runModeHint = nullptr;
    QWidget *m_paceRow = nullptr;       // 计算频率(只有跟随输入时显示)
    QComboBox *m_pace = nullptr;        // 每一帧 / 每隔几帧 / 每隔一段时间
    QSpinBox *m_paceValue = nullptr;    // 几帧，或者多少毫秒
    int m_manualRunMode = 0;  // 用户在代码模式下选的(下拉框的下标)，切回图形再切出来时还原
    bool m_runModeFromGraph = false;  // 上一次是不是按图形定的：图形代码被手改时沿用图形定的方式，不跳回默认
    QPushButton *m_multiButton = nullptr;
    QWidget *m_outputsBox = nullptr;
    QTableWidget *m_outputs = nullptr;
    QTabWidget *m_tabs = nullptr;
    VirtualChannelGraphEditor *m_graph = nullptr;
    CodeEditor *m_code = nullptr;
    QLabel *m_check = nullptr;           // 语法检查结果
    QTimer *m_checkTimer = nullptr;
    QTableWidget *m_trialInputs = nullptr;
    QLabel *m_trialResult = nullptr;
    std::unique_ptr<ScriptWatchdog> m_trialWatchdog;
    std::unique_ptr<FunctionScript> m_trialScript;
    QString m_trialKey;  // 编好的「试一下」脚本对应的代码 + 输出；变了就重新编
    int m_trialRuns = 0;
    QLabel *m_syncHint = nullptr;
    QLabel *m_error = nullptr;
};

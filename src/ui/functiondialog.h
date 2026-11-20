#pragma once

#include <QColor>
#include <QDialog>

class ChannelStore;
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

private:
    void addOutputRow(const QString &key = {}, const QString &name = {}, const QString &unit = {});
    void setMultiOutput(bool multi);
    void showError(const QString &error);
    // 运行方式：图形生成的代码按信号源定(实际通道 = 跟随输入，其他 = 持续生成)，下拉框灰掉；
    // 手写代码 / 多路输出由用户选，默认跟随输入
    void updateRunMode();
    bool save(QString *error);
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
    QPlainTextEdit *m_code = nullptr;
    QLabel *m_syncHint = nullptr;
    QLabel *m_error = nullptr;
};

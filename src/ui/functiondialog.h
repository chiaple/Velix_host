#pragma once

#include <QColor>
#include <QDialog>

class ChannelStore;
class FunctionManager;
class VirtualChannelManager;
class VirtualChannelGraphEditor;
class QFormLayout;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QLabel;
class QWidget;

// 新建 / 编辑 function：界面上只有这一个入口。
// 默认一路输出(跟以前的虚拟通道一样：名称、单位、图形 / 代码)；点「＋ 多路输出」后显示输出表，
// 脚本返回 {key: 值}，每个 key 一个通道。
//
// 现在背后还是两套引擎(见 docs/function-design.md)：
//   - 一路输出 → VirtualChannelManager(能在没有设备数据时按 tick.sampleRate 自己生成，有图形编辑)
//   - 多路输出 → FunctionManager
// 已有的 function 编辑时留在原来的引擎里；一路输出的虚拟通道改成多路时转成 FunctionManager 的 function。
class FunctionDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Target { New, VirtualChannel, Function };

    // target = VirtualChannel 时 index 是通道在 ChannelStore 里的编号；Function 时是 function 的编号
    FunctionDialog(ChannelStore *store, VirtualChannelManager *virtualChannels,
                   FunctionManager *functions, Target target = Target::New, int index = -1,
                   QWidget *parent = nullptr);

private:
    void addOutputRow(const QString &key = {}, const QString &name = {}, const QString &unit = {});
    void setMultiOutput(bool multi);
    void showError(const QString &error);
    bool save(QString *error);
    bool removeTarget(QString *error);
    bool graphAvailable() const;

    ChannelStore *m_store;
    VirtualChannelManager *m_virtualChannels;
    FunctionManager *m_functions;
    Target m_target;
    int m_index;
    bool m_multi = false;
    bool m_syncing = false;
    QColor m_color;

    QFormLayout *m_form = nullptr;
    QLineEdit *m_name = nullptr;
    QLineEdit *m_unit = nullptr;
    QPushButton *m_multiButton = nullptr;
    QWidget *m_outputsBox = nullptr;
    QTableWidget *m_outputs = nullptr;
    QTabWidget *m_tabs = nullptr;
    VirtualChannelGraphEditor *m_graph = nullptr;
    QPlainTextEdit *m_code = nullptr;
    QLabel *m_syncHint = nullptr;
    QLabel *m_error = nullptr;
};

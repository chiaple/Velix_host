#pragma once

#include <QColor>
#include <QDialog>

class ChannelStore;
class FunctionManager;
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
    QPushButton *m_multiButton = nullptr;
    QWidget *m_outputsBox = nullptr;
    QTableWidget *m_outputs = nullptr;
    QTabWidget *m_tabs = nullptr;
    VirtualChannelGraphEditor *m_graph = nullptr;
    QPlainTextEdit *m_code = nullptr;
    QLabel *m_syncHint = nullptr;
    QLabel *m_error = nullptr;
};

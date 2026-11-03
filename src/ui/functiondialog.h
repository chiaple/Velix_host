#pragma once

#include <QDialog>

class FunctionManager;
class QLineEdit;
class QPlainTextEdit;
class QTableWidget;
class QLabel;

// 新建 function：脚本一次执行，输出表里的每个 key 对应一个通道。
class FunctionDialog : public QDialog
{
    Q_OBJECT

public:
    explicit FunctionDialog(FunctionManager *manager, int editIndex = -1,
                            QWidget *parent = nullptr);

private:
    void addOutputRow(const QString &key = {}, const QString &name = {},
                      const QString &unit = {});

    FunctionManager *m_manager;
    int m_editIndex = -1;
    QLineEdit *m_name = nullptr;
    QPlainTextEdit *m_code = nullptr;
    QTableWidget *m_outputs = nullptr;
    QLabel *m_error = nullptr;
};

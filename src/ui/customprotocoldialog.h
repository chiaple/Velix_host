#pragma once

#include <QDialog>
#include <QJsonArray>

class QLabel;
class QPlainTextEdit;

// 自定义协议管理（第一版）：直接编辑 JSON 数组，保存前用 CustomProtocolStore 检查一遍。
// 格式见 docs/custom-protocol.md。以后会换成"列表 + 表单 + 十六进制测试区"，先让功能能用起来。
class CustomProtocolDialog : public QDialog
{
    Q_OBJECT

public:
    explicit CustomProtocolDialog(const QJsonArray &protocols, QWidget *parent = nullptr);

    QJsonArray protocols() const { return m_protocols; }

private:
    void save();
    void showError(const QString &message);

    QPlainTextEdit *m_editor;
    QLabel *m_error;
    QJsonArray m_protocols;
};

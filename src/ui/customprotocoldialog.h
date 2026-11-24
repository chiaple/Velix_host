#pragma once

#include <QDialog>
#include <QJsonArray>
#include <QList>

#include "comm/customprotocol.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QGroupBox;
class QLabel;
class CodeEditor;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QVBoxLayout;
class QWidget;

// 自定义协议管理：左边是协议列表，右边「帧格式」表单 + 「解析测试」。
// 表单只负责收集用户填的内容，最后拼成 JSON 交给 CustomProtocolDefinition::fromJson 检查，
// 这样格式校验只有一份（和读 .velix、测试用的是同一套）。
class CustomProtocolDialog : public QDialog
{
    Q_OBJECT

public:
    explicit CustomProtocolDialog(const QJsonArray &protocols, QWidget *parent = nullptr,
                                  bool embedded = false);

    QJsonArray protocols() const;
    bool commit(QString *error);

private:
    void buildUi();
    void loadDefinitions(const QJsonArray &protocols);

    void refreshList(int select);
    void currentChanged(int row);
    void addProtocol();
    void addExample(const CustomProtocolDefinition &example);
    void duplicateProtocol();
    void deleteProtocol();

    bool commitCurrent(QString *error);
    void loadDefinition(int index);
    CustomProtocolDefinition defaultDefinition() const;
    QString uniqueName(const QString &base) const;
    bool formDefinition(CustomProtocolDefinition *definition, QString *error) const;

    void updateFormatRows();   // 二进制 / 文本模板：显示各自要填的那几块
    void updateTemplatePreview();  // 模板下面列出拆出来的通道，写错了说哪里错
    bool isTextFormat() const;
    void updateLengthRows();
    void updateChecksumRows();
    void addFieldRow(const CustomField &field);
    void removeFieldRow();
    // 字段表(波形帧、静态帧共用)：建表、加一行、读成 JSON(数不对时 error 里说第几个字段，where 是前缀)
    QTableWidget *makeFieldTable(QWidget *parent);
    static void addFieldRow(QTableWidget *table, const CustomField &field);
    static bool tableFields(const QTableWidget *table, QJsonArray *fields, QString *error, const QString &where);

    // 静态帧：每种一个小框(认帧的字节、帧长、字段表)，直接从控件读，不另存一份
    struct StaticFrameEditor
    {
        QWidget *box = nullptr;
        QSpinBox *offset = nullptr;
        QLineEdit *match = nullptr;
        QWidget *lengthRow = nullptr;
        QSpinBox *length = nullptr;
        QTableWidget *fields = nullptr;
    };
    void addStaticFrame(const CustomStaticFrame &frame);
    void removeStaticFrame(QWidget *box);
    void clearStaticFrames();
    void renumberStaticFrames();
    QList<StaticFrameEditor> m_staticEditors;
    QGroupBox *m_staticGroup = nullptr;
    QVBoxLayout *m_staticLayout = nullptr;

    void parseTest();
    void save();
    void showError(const QString &message);

    QList<CustomProtocolDefinition> m_definitions;
    int m_current = -1;
    bool m_loading = false;
    bool m_embedded = false;  // 正在把定义填进表单，别让控件的信号反过来改数据

    QListWidget *m_list = nullptr;
    QWidget *m_formPage = nullptr;
    QLineEdit *m_name = nullptr;
    QComboBox *m_format = nullptr;
    QFormLayout *m_basicForm = nullptr;
    QGroupBox *m_lengthGroup = nullptr;
    QGroupBox *m_fieldsGroup = nullptr;
    QGroupBox *m_checksumGroup = nullptr;
    QGroupBox *m_templateGroup = nullptr;
    QPlainTextEdit *m_templates = nullptr;
    QPlainTextEdit *m_staticTemplates = nullptr;  // 静态通道模板
    QLabel *m_templatePreview = nullptr;
    QGroupBox *m_scriptGroup = nullptr;   // JavaScript 解析函数
    QLineEdit *m_scriptChannels = nullptr;  // 「Speed[rpm], Iq[A]」
    CodeEditor *m_script = nullptr;
    QLabel *m_scriptCheck = nullptr;
    QString formatKey() const;  // binary / text / script
    QLabel *m_testHint = nullptr;
    QLineEdit *m_header = nullptr;
    QLineEdit *m_tail = nullptr;

    QComboBox *m_lengthMode = nullptr;
    QWidget *m_fixedLengthPage = nullptr;
    QWidget *m_fieldLengthPage = nullptr;
    QSpinBox *m_frameLength = nullptr;
    QSpinBox *m_lengthOffset = nullptr;
    QComboBox *m_lengthSize = nullptr;
    QComboBox *m_lengthEndian = nullptr;
    QCheckBox *m_includesHeader = nullptr;
    QSpinBox *m_payloadStart = nullptr;
    QSpinBox *m_trailerLength = nullptr;

    QTableWidget *m_fields = nullptr;
    QSpinBox *m_matchOffset = nullptr;  // 波形帧怎么认(可以不写)
    QLineEdit *m_matchBytes = nullptr;
    QPushButton *m_removeField = nullptr;

    QComboBox *m_checksumType = nullptr;
    QWidget *m_checksumDetails = nullptr;
    QSpinBox *m_checksumOffset = nullptr;
    QSpinBox *m_checksumFrom = nullptr;
    QSpinBox *m_checksumTo = nullptr;
    QComboBox *m_checksumEndian = nullptr;
    QCheckBox *m_checksumComplement = nullptr;

    // 说明行(#CH / #DT / #ID / #VAL)的前缀和分隔符
    QGroupBox *m_descriptorGroup = nullptr;
    QLineEdit *m_prefixChannels = nullptr;
    QLineEdit *m_prefixInterval = nullptr;
    QLineEdit *m_prefixDeviceId = nullptr;
    QLineEdit *m_prefixStatic = nullptr;
    QLineEdit *m_assign = nullptr;
    QLineEdit *m_separator = nullptr;
    DescriptorSyntax formSyntax() const;
    void loadSyntax(const DescriptorSyntax &syntax);

    QPlainTextEdit *m_testInput = nullptr;
    QPlainTextEdit *m_testOutput = nullptr;
    QLabel *m_error = nullptr;
    QPushButton *m_saveButton = nullptr;
};

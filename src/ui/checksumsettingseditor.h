#pragma once

#include "comm/checksum.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

// 校验参数编辑：算法(标准预设或自定义 6 个参数)、字节区间、输出写法。
// 校验计算器窗口和流程「计算校验」步骤共用。
// 选预设就填上参数；改了参数就变成「自定义」(参数正好等于某个预设时自动认回来)；
// 填得不对的参数标红、不生效(settings() 还是上一次有效的)
class ChecksumSettingsEditor : public QWidget
{
    Q_OBJECT

public:
    // Wide：每类参数一行(校验计算器窗口)；Compact：6 个参数分两行，适合对话框
    enum class Layout { Wide, Compact };
    explicit ChecksumSettingsEditor(Layout layout, QWidget *parent = nullptr);

    Checksum::Settings settings() const { return m_settings; }
    void setSettings(const Checksum::Settings &settings);  // 不发 changed
    void setOutputNote(const QString &text);                // 输出格式后面的说明，空 = 不显示
    bool hasError() const;                                  // 有标红的参数
    // 算法下拉框里加上 ${变量}(流程步骤用)：选了就运行时按变量的值找预设，参数不再可编辑
    void setVariableNames(const QStringList &names);

signals:
    void changed();

private:
    void applyPreset(int index);
    void parametersEdited();
    void outputEdited();
    void updateFields();
    void updateSummary();
    bool variableModel() const { return m_settings.preset.contains(QLatin1String("${")); }
    int customIndex() const;  // 「自定义」是最后一项

    Checksum::Settings m_settings;
    bool m_updating = false;

    QComboBox *m_model = nullptr;
    QSpinBox *m_width = nullptr;
    QLineEdit *m_poly = nullptr;
    QLineEdit *m_init = nullptr;
    QLineEdit *m_xorOut = nullptr;
    QCheckBox *m_refIn = nullptr;
    QCheckBox *m_refOut = nullptr;
    QLabel *m_summary = nullptr;
    QLineEdit *m_start = nullptr;
    QLineEdit *m_end = nullptr;
    QLineEdit *m_excludeTail = nullptr;
    QLabel *m_rangeError = nullptr;
    QComboBox *m_base = nullptr;
    QComboBox *m_order = nullptr;
    QCheckBox *m_prefix = nullptr;
    QCheckBox *m_uppercase = nullptr;
    QLabel *m_outputNote = nullptr;
};

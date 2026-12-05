#pragma once

#include <QJsonObject>
#include <QWidget>

#include <vector>

class ChannelStore;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QWidget;
class QTableWidget;
class QToolButton;
class QVBoxLayout;

// function「内置运算」的编辑器：信号源 → 若干处理步骤(加减乘除、滤波、窗口统计、频谱……) → 条件分支 → 输出。
// 编辑的是图形 JSON(格式见 data/functiongraph.h)，由 FunctionGraph 编译执行
class VirtualChannelGraphEditor : public QWidget
{
    Q_OBJECT

public:
    explicit VirtualChannelGraphEditor(ChannelStore *store, QWidget *parent = nullptr);

    void resetToDefault();
    QJsonObject graph() const;
    void setGraph(const QJsonObject &graph);  // 放进来后发一次 graphChanged

signals:
    void graphChanged();

private:
    void refreshChannels();
    void updateSourceFields();
    void addStep(const QString &op = QStringLiteral("+"), const QString &value = QStringLiteral("1"));
    void rebuildStepCards();
    void moveStep(int index, int delta);
    void removeStep(int index);
    void refreshStepValues();
    void refreshConditionValues();
    void updateConditionFields();
    void changed();

    ChannelStore *m_store;
    QFormLayout *m_sourceForm = nullptr;
    QComboBox *m_source = nullptr;
    QComboBox *m_channel = nullptr;
    QDoubleSpinBox *m_amplitude = nullptr;
    QDoubleSpinBox *m_frequency = nullptr;
    QDoubleSpinBox *m_phase = nullptr;
    QDoubleSpinBox *m_constant = nullptr;
    QDoubleSpinBox *m_sampleRate = nullptr;
    QCheckBox *m_conditionEnabled = nullptr;
    QComboBox *m_conditionOp = nullptr;
    QWidget *m_conditionFields = nullptr;
    QComboBox *m_conditionValue = nullptr;
    QComboBox *m_trueValue = nullptr;
    QComboBox *m_falseValue = nullptr;
    struct Step
    {
        QString op;
        QString value;
        QString value2;  // 限幅的上限
    };
    std::vector<Step> m_steps;
    QWidget *m_stepCards = nullptr;
    QVBoxLayout *m_stepLayout = nullptr;
    QToolButton *m_addStep = nullptr;
    bool m_loading = false;
};

#pragma once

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

// 虚拟通道的线性公式编辑器：信号源 → 若干加减乘除步骤 → 输出。
// 生成的代码带一段 base64 JSON 和哈希；代码没被手改时，可以反解析回图形。
class VirtualChannelGraphEditor : public QWidget
{
    Q_OBJECT

public:
    explicit VirtualChannelGraphEditor(ChannelStore *store, QWidget *parent = nullptr);

    void resetToDefault();
    QString code() const;
    bool applyCode(const QString &code);

signals:
    void graphChanged(const QString &code);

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
    QString sourceExpression() const;
    QString stepExpression(const QString &value) const;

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

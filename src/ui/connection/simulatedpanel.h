#pragma once

#include "ui/connection/connectionpanel.h"

class QCheckBox;
class SimulatedSource;

// 测试数据：不接硬件，生成 7 路演示波形、3 路姿态、三相电流、状态、风矢量和几行文字，还能模拟 Bootloader 收文件。
// 唯一的参数：要不要附带 6×8 温度阵列(多 48 路，给阵列图用)
class SimulatedPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit SimulatedPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("simulated"); }
    QString title() const override { return tr("测试数据"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool) override {}
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;

private:
    SimulatedSource *m_simulated;
    QCheckBox *m_array;
    QCheckBox *m_image;
};

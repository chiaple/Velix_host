#pragma once

#include "ui/connection/connectionpanel.h"

class SimulatedSource;

// 测试数据：不接硬件，生成 7 路演示波形、3 路姿态、三相电流和几行文字，还能模拟 Bootloader 收文件。没有参数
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
    QJsonObject saveSettings() const override { return {}; }
    void loadSettings(const QJsonObject &) override {}

private:
    SimulatedSource *m_simulated;
};

#pragma once

#include "ui/tile.h"

class QDoubleSpinBox;
class CommandStore;
namespace Automation { class AutomationStore; }

// 精确输入一个共享参数；只绑定自动化里的静态文本变量，不直接发送设备命令。
class NumberTile : public Tile
{
    Q_OBJECT
public:
    NumberTile(const QString &title, Automation::AutomationStore *store, CommandStore *commands,
               QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("number"); }
    QSize defaultGridSize() const override { return {55, 18}; }
    QSize minimumGridSize() const override { return {35, 15}; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void refresh();
    Automation::AutomationStore *m_store;
    CommandStore *m_commands;
    QDoubleSpinBox *m_box;
    QString m_variable;
    QString m_commandId;
    double m_minimum = -1000000;
    double m_maximum = 1000000;
    int m_decimals = 2;
    QString m_unit;
};

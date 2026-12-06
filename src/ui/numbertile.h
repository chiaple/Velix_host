#pragma once

#include "ui/tile.h"

class QDoubleSpinBox;
class QLineEdit;
class CommandStore;
namespace Automation { class AutomationStore; }

// 精确输入一个共享变量：数字(带范围、小数位数、单位)或文字(型号、固件标签这类)。
// 改了可以顺带发一条带 ${value} 的指令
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
    QString titleText() const override;

private:
    void refresh();
    void sendValue(double value, const QString &text);
    bool isText() const { return m_mode == QLatin1String("text"); }
    Automation::AutomationStore *m_store;
    CommandStore *m_commands;
    QDoubleSpinBox *m_box;
    QLineEdit *m_edit;
    // "number" / "text"。新建的默认文字(什么都能输)；老布局没写 mode 的按数字读
    QString m_mode = QStringLiteral("text");
    QString m_variable;
    QString m_commandId;
    double m_minimum = -1000000;
    double m_maximum = 1000000;
    int m_decimals = 2;
    QString m_unit;
};

#pragma once

#include "comm/modbus.h"

#include <QWidget>

class QComboBox;
class QLineEdit;
class QSpinBox;

// 指令对话框里「Modbus」格式的表单：选操作、站号、测点或地址、值、类型、字节序，拼成一行 Modbus 命令
// (W06 40101 ${value} 这种，见 comm/modbuscommand.h)。也能把写好的命令读回表单，读不回的(手写的复杂命令)保持原样
class ModbusCommandEditor : public QWidget
{
    Q_OBJECT

public:
    explicit ModbusCommandEditor(QWidget *parent = nullptr);

    void setPoints(const QList<Modbus::Point> &points, int base = 0);  // 测点下拉框里列的点(Modbus 连接「寄存器…」里的)
    // 按命令填表单；认不出返回 false，表单不变
    bool setCommand(const QString &command);
    QString command() const;  // 按表单拼的命令

    // 命令读回表单 / 表单拼命令，单元测试直接用
    struct Parts
    {
        QString op = QStringLiteral("W");  // W W05 W06 W15 W16 R01 R02 R03 R04
        int slave = -1;                    // -1 = 用连接的站号
        QString target;
        QString value = QStringLiteral("${value}");
        int count = 1;
        QString type;   // 空 = 默认；uint16 int16 uint32 int32 float32 hex
        QString order;  // 空 = 默认；abcd cdab
    };
    static bool split(const QString &command, Parts *out);
    static QString join(const Parts &parts);

signals:
    void edited();  // 用户在表单上改了，command() 变了

private:
    void updateVisibility();
    void emitEdited();

    bool m_loading = false;
    QComboBox *m_op;
    QSpinBox *m_slave;
    QComboBox *m_target;
    QLineEdit *m_value;
    QSpinBox *m_count;
    QComboBox *m_type;
    QComboBox *m_order;
};

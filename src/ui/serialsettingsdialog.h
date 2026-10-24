#pragma once

#include <QDialog>

#include "comm/serialoptions.h"

class QCheckBox;
class QComboBox;
class QLabel;
class SerialSource;

// 串口设置(工具栏波特率旁边的 ⚙)：
//   - 数据位、校验、停止位、流控：点「保存」生效；串口开着也当场生效，以后打开都用这一套
//   - DTR、RTS：两根控制线，勾上是拉高(有效)，去掉是拉低，点一下马上改，不用保存。
//     常用来手动复位板子、让板子进 Bootloader。只有串口开着才能点
class SerialSettingsDialog : public QDialog
{
    Q_OBJECT

public:
    SerialSettingsDialog(const SerialOptions &options, SerialSource *serial, QWidget *parent = nullptr);

    SerialOptions options() const;  // 点了「保存」后用

private:
    void refreshLines();  // DTR / RTS 勾选框跟着串口现在的状态走

    SerialSource *m_serial;
    QComboBox *m_dataBits;
    QComboBox *m_parity;
    QComboBox *m_stopBits;
    QComboBox *m_flow;
    QCheckBox *m_dtr;
    QCheckBox *m_rts;
    QLabel *m_lineHint;
};

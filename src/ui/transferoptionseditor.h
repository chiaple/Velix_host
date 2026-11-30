#pragma once

#include <QWidget>

#include "comm/filetransfer.h"

class QCheckBox;
class QComboBox;
class QLineEdit;
class QFormLayout;
class QLabel;
class QSpinBox;

// 选传输方式的表单：流程的「传输文件」步骤、手动发文件时弹的窗口都用它(文件区只放文件，不设传法)。
//   传输方式 [YMODEM ▾]
//   等接收方 [30 秒]          (XMODEM / YMODEM：最多等多久接收方发 'C')
//   每块     [256 字节]       (原样发送)
//   间隔     [10 ms]          (原样发送)
//   地址 / 擦除 / 校验 / 运行     (STM32 串口 ISP)
class TransferOptionsEditor : public QWidget
{
    Q_OBJECT

public:
    explicit TransferOptionsEditor(QWidget *parent = nullptr);

    void setValue(const TransferOptions &options);
    TransferOptions value() const;

signals:
    void changed();

private:
    void refresh();

    QFormLayout *m_form;
    QComboBox *m_protocol;
    QSpinBox *m_handshake;
    QSpinBox *m_chunk;
    QSpinBox *m_interval;
    // STM32 串口 ISP：写到哪、擦除、校验、运行
    QLineEdit *m_address;
    QCheckBox *m_erase;
    QCheckBox *m_verify;
    QCheckBox *m_go;
    QWidget *m_ispChecks = nullptr;
    // 外部烧录工具
    QComboBox *m_tool;
    QWidget *m_programRow;
    QLineEdit *m_program;
    QLineEdit *m_device;
    QLineEdit *m_interface;
    QSpinBox *m_speed;
    QLineEdit *m_arguments;
    QLabel *m_toolHint;
};

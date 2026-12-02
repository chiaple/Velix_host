#pragma once

class QComboBox;
class QWidget;

// 自定义协议窗口拆成几个 .cpp(主体、界面搭建、解析测试)后，几处共用的小部件
namespace CustomProtocolDialogParts {
QComboBox *makeEndianCombo(QWidget *parent);  // 字节序：小端 / 大端
}

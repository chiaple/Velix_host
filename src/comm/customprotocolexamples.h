#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

#include "comm/customprotocol.h"

// 自定义协议的内置示例：「设置」→「协议」→「＋ 新建」菜单里列出来，选了就复制一份到用户的协议列表。
// 每个示例带一段样例数据和应该拆出来的值，单元测试逐个核对，示例不会悄悄坏掉
namespace CustomProtocolExamples {

struct Example
{
    QString title;        // 菜单里显示的名字(也是加进列表时的协议名)
    QString description;  // 菜单项的提示：适合什么设备
    CustomProtocolDefinition definition;
    QByteArray sample;    // 设备会发的一段数据(二进制帧是字节，文本是一行文字)
    QList<float> expected;  // sample 应该拆出来的通道值
};

QList<Example> all();

// 新建「JavaScript 函数」协议时放进代码框的例子：帧头 AA 55、个数、若干 int16、CRC16(Modbus)
QString defaultScript();

} // namespace CustomProtocolExamples

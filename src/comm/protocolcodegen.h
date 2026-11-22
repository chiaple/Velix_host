#pragma once

#include <QString>

struct CustomProtocolDefinition;

// 按自定义协议的定义生成单片机端发送用的 C 代码(一个头文件，C99，不用 malloc、不用数学库)：
//   - 二进制帧：一个结构体放各通道的实际值(float)，xxx_pack(&值, buf) 按定义换算成原始值、
//     写帧头、长度字段、各字段(字节序)、校验、帧尾，返回帧长；用到的校验算法一起生成
//   - 文本模板：xxx_format(&值, buf, 大小) 用 snprintf 按第一行模板拼一行文字
//   - JavaScript 函数格式没法反推，返回 false
// 长度字段的协议按「所有字段都在」算出一个固定帧长
namespace ProtocolCodegen {

bool generateC(const CustomProtocolDefinition &definition, QString *code, QString *error = nullptr);

// 通道名 → C 的标识符：只留字母数字下划线，不能用数字开头，空的用 ch + 序号
QString identifier(const QString &name, int index);

} // namespace ProtocolCodegen

#pragma once

#include <QJsonObject>
#include <QString>

#include <functional>
#include <optional>

// 自动化流程引擎(见 docs/automation-design.md)。src/automation/ 下的东西都放在这个命名空间里
namespace Automation {

// 字段提取：从设备回的一行文字里取出要判断的那部分。
// 比如 "INV Flash CRC :0xb76a"，按"关键字 INV Flash CRC 之后"取出 "0xb76a"。
// 怎么取由用户配置，代码里不写死任何设备的字段名
struct Extract
{
    enum class Mode {
        WholeLine,     // 整行
        AfterKeyword,  // 关键字之后：从关键字后第 position 位起取 length 位(position 为 0 时是老写法：跳过空格和 : =，取到行尾)
        Split,         // 按分隔符切开，取第 index 段(负数从后往前数，-1 是最后一段)
        Fixed,         // 从第 offset 个字符起取 length 个(length 为 -1 取到行尾)
        Regex,         // 正则：有括号取第 1 个括号里的，没有括号取整个匹配
        Json,          // 这一行是 JSON：按路径取，比如 "inv.crc"、"list.0"
        Channel,       // 不看文字行，取某个通道(设备通道或 function 输出)的数值，比如温度 > 80
    };

    Mode mode = Mode::WholeLine;
    QString keyword;    // AfterKeyword
    QString delimiter;  // AfterKeyword(可空，只有 position 为 0 时用)、Split(必填)
    int index = 0;      // Split
    int offset = 0;     // Fixed，从 0 数
    int length = -1;    // Fixed、AfterKeyword：取几个字符，-1 取到行尾
    // AfterKeyword：从关键字后面第几位开始取，从 1 数，空格、冒号都算一位，不跳过。
    //   "INV Flash CRC    :0xb76a" 关键字 INV Flash CRC，第 6 位起取 6 位 = "0xb76a"
    // 0 是老写法：自动跳过空格和一个 : 或 =，取到行尾。配置文件里没写 position 的按 0 读，老配置意思不变；
    // 新建的默认是 1(原样取，不跳过)
    int position = 1;
    QString pattern;    // Regex
    QString path;       // Json
    QString channel;    // Channel：通道名(通道列表里显示的名字)
    bool caseSensitive = true;  // AfterKeyword 找关键字时分不分大小写

    // 从配置读。写错了(模式不认识、必填项没填、正则写错)返回 false，error 里写原因
    static bool fromJson(const QJsonObject &json, Extract &out, QString *error);
    QJsonObject toJson() const;

    bool isChannel() const { return mode == Mode::Channel; }
};

// 读通道的值：通道名 + 帧号(负数 = 最新的有效值)。没有这个通道、或者这一帧没有有效值(NaN)时返回空。
// 引擎不认识 ChannelStore(界面那层的主窗口把它接上)，这样单元测试可以随便喂值
using ChannelReader = std::function<std::optional<double>(const QString &channel, qint64 frame)>;

// 通道值写成文字交给条件判断(跟设备发来的数字一样比)
QString channelValueText(double value);

// 按规则从 line 里取值(Channel 模式不看文字行，这里总是取不到，由规则引擎 / 流程按帧去读)。取不到(关键字不在这一行、段数不够……)返回空的 optional，
// 后面的条件判断里就是"字段不存在"。
//
// std::optional<QString>(C++17)：要么装着一个 QString，要么什么都没有。
// 比返回空字符串表达得清楚："取到了一个空值"和"根本没取到"是两回事
std::optional<QString> extract(const Extract &rule, const QString &line);

} // namespace Automation

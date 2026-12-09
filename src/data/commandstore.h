#pragma once

#include "comm/checksum.h"

#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

// 一条自定义指令，跟 VOFA 的"命令"一样：起个名字、存好要发的内容，点一下就发。
// 内容可以是文本(比如 STOP，末尾自动加换行)，也可以是十六进制字节(比如 AA 55 01，原样发出去)
struct Command
{
    // Modbus：内容是一行 Modbus 命令(W06 40101 ${value} 这种，见 comm/modbuscommand.h)，
    //   只在 Modbus 连接下有用，发送时末尾加换行、不用行尾设置
    enum class Format { Text, Hex, Modbus };

    QString id;                      // 唯一编号，改名、改内容都不变。以后按钮控件绑定指令时认它
    QString name;                    // 列表里显示的名字，比如"停止"
    QString content;                 // 文本："STOP"；十六进制："AA 55 01"
    Format format = Format::Text;
    QByteArray lineEnding = "\r\n";  // 只对文本有用；十六进制写什么字节就发什么字节
    QString group;                   // 分组名字，空 = 未分组。侧边栏按组分段显示
    int intervalMs = 1000;           // 循环发送时每隔多少毫秒发一次(循环开没开不存，重启后都是停的)
    // 十六进制指令发送时在末尾自动补校验(文本指令不加)：
    //   从第 checksumFrom 个字节(0 开始，跳过帧头)算到最后一个字节，算出来的值按 checksumBigEndian 写在最后。
    //   Modbus RTU 是 CRC16 (Modbus)、低字节在前
    Checksum::Type checksum = Checksum::Type::None;
    int checksumFrom = 0;
    bool checksumBigEndian = false;

    static constexpr int kMinIntervalMs = 10;  // 太快了串口和命令行都扛不住

    // 真正要发出去的字节。十六进制写错了(包括还有 ${value:…} 没填)返回空，ok 置成 false
    QByteArray payload(bool *ok = nullptr) const;
    // 填值按文字换(文本和 Modbus)；十六进制按类型编成字节
    bool textLike() const { return format != Format::Hex; }
    static QString formatName(Format format);           // "text" / "hex" / "modbus"，存文件用
    static Format formatFromName(const QString &name);  // 认不出的当文本

    // 填值：内容里的 ${name} 换成值(调用前先复制一份，不改侧边栏里的那条)。
    //   文本：${name} 换成 text(调用方按要显示的小数位写好的)
    //   十六进制：${name:类型} 按类型编成字节，比如 ${value:i16le*10}(见 HexValue)
    // 十六进制里写错了(没写类型、类型不认得)返回 false，error 写原因
    bool fill(const QString &name, double value, const QString &text, QString *error = nullptr);
    // 内容里有没有 ${name}(十六进制里也认 ${name:…})，有才能拿来填值
    bool hasPlaceholder(const QString &name) const;

    // 十六进制文字 -> 字节。字节之间可以用空格、逗号隔开，可以带 0x：
    // "AA 55 01"、"AA5501"、"0xAA, 0x55, 0x1" 都是 AA 55 01。单个数字当一个字节("5" 是 05)
    static QByteArray parseHex(const QString &text, bool *ok = nullptr);

    // 转义字符换成真正的字节(命令行输入框发送前用)：
    //   \n 换行  \r 回车  \t Tab  \0 0x00  \xHH 任意一个字节(两位十六进制)  \\ 反斜杠本身
    // 认不出的(比如 \q、\x 后面不是两位十六进制)原样保留，不吞字。其余文字按 UTF-8
    static QByteArray unescape(const QString &text);
    // 反过来：发出去的字节写成看得见的文字，命令行里显示用。
    // 可打印的照原样，\r \n \t 写成转义，其余控制字节写成 \xHH；中文这类按 UTF-8 显示
    static QString escapeForDisplay(const QByteArray &bytes);
};

// 所有自定义指令，按列表顺序排。
// 存进工作台布局文件(跟页面、控件一起)，换电脑、把布局分享给别人时指令跟着走
class CommandStore : public QObject
{
    Q_OBJECT

public:
    explicit CommandStore(QObject *parent = nullptr);

    int count() const { return int(m_commands.size()); }
    const Command &at(int index) const { return m_commands.at(index); }
    int indexOf(const QString &id) const;  // 找不到返回 -1

    QString add(Command command);                     // 没有编号就分配一个，返回编号
    void update(int index, const Command &command);  // 编号保持原来的
    void remove(int index);

    // 分组：按每个组第一次出现的顺序列出所有组名，未分组("")也算一个(有未分组的指令时)
    QStringList groups() const;
    // 拖动排序：把指令 id 挪到 group 组里、beforeId 这条的前面；beforeId 空 = 放到这个组最后。
    // 组里还没有指令(新组)就放到整个列表最后
    void moveTo(const QString &id, const QString &group, const QString &beforeId = {});
    // 整组改名(改成已有的组名就是合并)；newName 空 = 这组的指令都变成未分组
    void renameGroup(const QString &oldName, const QString &newName);

    // 存取布局文件里的 "commands" 数组
    QJsonArray toJson() const;
    void loadJson(const QJsonArray &array);  // 整个换掉

signals:
    void changed();  // 增、删、改、整个换掉之后都会发

private:
    QList<Command> m_commands;
};

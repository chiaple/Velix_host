#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>

// 一条自定义指令，跟 VOFA 的"命令"一样：起个名字、存好要发的内容，点一下就发。
// 内容可以是文本(比如 STOP，末尾自动加换行)，也可以是十六进制字节(比如 AA 55 01，原样发出去)
struct Command
{
    enum class Format { Text, Hex };

    QString id;                      // 唯一编号，改名、改内容都不变。以后按钮控件绑定指令时认它
    QString name;                    // 列表里显示的名字，比如"停止"
    QString content;                 // 文本："STOP"；十六进制："AA 55 01"
    Format format = Format::Text;
    QByteArray lineEnding = "\r\n";  // 只对文本有用；十六进制写什么字节就发什么字节

    // 真正要发出去的字节。十六进制写错了返回空，ok 置成 false
    QByteArray payload(bool *ok = nullptr) const;

    // 十六进制文字 -> 字节。字节之间可以用空格、逗号隔开，可以带 0x：
    // "AA 55 01"、"AA5501"、"0xAA, 0x55, 0x1" 都是 AA 55 01。单个数字当一个字节("5" 是 05)
    static QByteArray parseHex(const QString &text, bool *ok = nullptr);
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

    // 存取布局文件里的 "commands" 数组
    QJsonArray toJson() const;
    void loadJson(const QJsonArray &array);  // 整个换掉

signals:
    void changed();  // 增、删、改、整个换掉之后都会发

private:
    QList<Command> m_commands;
};

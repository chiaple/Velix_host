#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>

#include "comm/filetransfer.h"

// 文件区里的一个文件：起个名字，记住它在电脑上的位置和默认怎么传。
//
// 只记路径，不把文件内容存进来：每次发送前重新从磁盘读。
// 改完固件重新编译、覆盖了同名文件，下次发的就是新的，不用重新添加
struct FileEntry
{
    QString id;    // 唯一编号，流程的「传输文件」步骤认它
    QString name;  // 列表里显示的名字，比如"固件"
    QString path;  // 电脑上的完整路径
    TransferOptions options;  // 默认的传输方式

    QString fileName() const;  // 路径里的文件名部分，YMODEM 发给接收方
    // 读出文件内容。文件不在了、读不了返回 false，error 里写原因
    bool read(QByteArray *data, QString *error) const;

    // CRC32(跟 zip、以太网同一种)，列表里显示，方便确认是不是同一个文件
    static quint32 crc32(QByteArrayView data);
};

// 文件区：所有文件，按列表顺序。存进工作台布局文件的 "files"(跟指令一样)
class FileStore : public QObject
{
    Q_OBJECT

public:
    explicit FileStore(QObject *parent = nullptr);

    int count() const { return int(m_files.size()); }
    const FileEntry &at(int index) const { return m_files.at(index); }
    int indexOf(const QString &id) const;  // 找不到返回 -1

    QString add(FileEntry file);  // 没有编号就分配一个，返回编号
    void update(int index, const FileEntry &file);
    void remove(int index);

    QJsonArray toJson() const;
    void loadJson(const QJsonArray &array);

signals:
    void changed();

private:
    QList<FileEntry> m_files;
};

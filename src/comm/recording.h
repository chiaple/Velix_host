#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

// 录制文件(.vxrec)：把收到的原始字节连同到达时间存下来，以后用「回放文件」按原来的节奏重放。
//
// 文件格式(二进制，小端)：
//   "VXREC3\n"                         开头 7 个字节
//   uint32 元数据长度 · 元数据(UTF-8 JSON)   function 定义(老录制是虚拟通道定义)
//   重复：uint32 距开始多少毫秒 · uint32 这一段多少字节 · 字节本身
// VXREC3 的长度最高位为 1 表示 JSON 事件标记，其余记录仍是原始字节。
// 也兼容 VXREC2 和旧的 VXREC1(没有元数据)
// 存原始字节而不是解析后的波形：回放时走跟真设备一样的解析流程，换了协议设置也能重新解析

namespace Recording {

struct Marker
{
    quint32 timeMs = 0;
    QString text;
    QString kind = QStringLiteral("manual");
};

struct Chunk
{
    quint32 timeMs = 0;  // 距录制开始多少毫秒
    QByteArray data;
};

// 读整个录制文件。不是录制文件、或者文件坏了(读到一半断了)返回 false，error 里写原因；坏的部分之前的照样返回
bool load(const QString &path, QList<Chunk> *chunks, QString *error,
          QJsonObject *metadata = nullptr, QList<Marker> *markers = nullptr);

} // namespace Recording

// 录制：start 开一个文件，之后每次 record 追加一段，stop 关掉
class Recorder : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    bool start(const QString &path, QString *error);
    bool start(const QString &path, const QJsonObject &metadata, QString *error);
    void record(const QByteArray &data);
    void stop();
    bool addMarker(const QString &text, const QString &kind = QStringLiteral("manual"), QString *error = nullptr);

    bool isRecording() const { return m_file.isOpen(); }
    qint64 elapsedMs() const { return isRecording() ? m_clock.elapsed() : 0; }
    qint64 bytesRecorded() const { return m_bytes; }
    QString path() const { return m_file.fileName(); }

private:
    QFile m_file;
    QElapsedTimer m_clock;
    qint64 m_bytes = 0;
    QJsonObject m_metadata;
};

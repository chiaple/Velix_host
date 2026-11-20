#pragma once

#include <QFile>
#include <QList>
#include <QString>

class ChannelStore;

// 边收边写 CSV：录制的时候把解析后的通道数据(包括 function 算出来的)一帧一行追加到文件里，
// 不受缓冲区大小限制，录多久存多久。格式跟「导出 CSV」一样(帧号、时间、每个通道一列)，可以直接再导入。
//
// 不自己接数据：主窗口隔一会儿调一次 flush，把上次以来新收到的帧从数据中心里读出来写掉。
// 表头在第一次有数据时写，列是那时候有的通道；之后新加的通道不进这个文件
class CsvStream
{
public:
    bool start(const QString &path, const ChannelStore &store, QString *error = nullptr);
    // 写上次以来新收到的帧。frameIntervalUs > 0 时「时间 (s)」那一列有值(设备的 #DT 可能连上一会儿才到)。
    // 写失败返回 false(磁盘满了这种)，文件会关掉
    // readyFrames：只写到这一帧之前(function 在后台算时，最近几帧的输出还没写回来，先不写，下次再写)；-1 = 全写
    bool flush(const ChannelStore &store, double frameIntervalUs, QString *error = nullptr, qint64 readyFrames = -1);
    void stop(const ChannelStore &store, double frameIntervalUs);

    bool isActive() const { return m_file.isOpen(); }
    QString path() const { return m_file.fileName(); }
    qint64 rowsWritten() const { return m_rows; }
    // 两次 flush 之间来的帧太多、已经被挤出缓冲区，没写进去的帧数
    qint64 framesLost() const { return m_lost; }

private:
    QFile m_file;
    qint64 m_next = 0;  // 下一个要写的帧号
    QList<int> m_channels;
    bool m_headerWritten = false;
    qint64 m_rows = 0;
    qint64 m_lost = 0;
};

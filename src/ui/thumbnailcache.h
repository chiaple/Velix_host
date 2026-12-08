#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

class QMediaPlayer;
class QTimer;
class QVideoFrame;
class QVideoSink;

// 文件管理器控件的缩略图：图片按比例缩小，视频取开头附近的一帧。
// 生成好的存进本机缓存目录(下次打开不用重新生成，在线文件也不用再连一次)，内存里再留一份最近用过的。
//
// thumbnail() 有就直接返回；没有就排队生成，好了发 ready(key)，生成不了的记下来不再试。
// 后要的先生成(列表滚到哪儿先生成哪儿)；图片在后台线程读，视频一次只解一个
class ThumbnailCache : public QObject
{
    Q_OBJECT

public:
    enum class Kind { None, Image, Video };
    static constexpr int kSize = 320;  // 缩略图最长边(像素)

    static ThumbnailCache *instance();
    explicit ThumbnailCache(QObject *parent = nullptr);
    ~ThumbnailCache() override;

    // 按文件名认：图片、视频，别的没有缩略图
    static Kind kindOf(const QString &fileName);
    // 一个文件的缩略图编号：本机文件按路径、大小、修改时间(改了重新生成)，没下载的在线文件按在线来源
    static QString keyOf(const QString &path, const QString &remote);

    // path：本机路径；remote：在线来源(FileEntry::remote)，本机没有文件时用它在线取(只有视频)
    QImage thumbnail(const QString &path, const QString &remote);
    bool hasFailed(const QString &key) const { return m_failed.contains(key); }

    // 缓存目录(测试里换成临时目录)
    void setCacheDir(const QString &dir) { m_cacheDir = dir; }
    QString cacheDir() const;

signals:
    void ready(const QString &key);

private:
    struct Job
    {
        QString key;
        QString path;    // 本机文件；空的是在线文件
        QString remote;
        Kind kind = Kind::None;
    };

    QString cacheFile(const QString &key) const;
    void enqueue(const Job &job);
    void pump();
    void finish(const QString &key, const QImage &image, bool fromDisk = false);
    void startVideo(const Job &job);
    void videoFrame(const QVideoFrame &frame);
    void videoDone(const QImage &image);

    QCache<QString, QImage> m_memory;
    QSet<QString> m_failed;
    QSet<QString> m_queued;
    QList<Job> m_queue;  // 最后一个最先做
    int m_imageJobs = 0;
    QString m_cacheDir;

    // 视频：一次一个
    bool m_videoBusy = false;
    QString m_videoKey;
    qint64 m_videoTarget = 0;  // 取第几毫秒的画面
    bool m_videoSeeked = false;
    QMediaPlayer *m_player = nullptr;
    QVideoSink *m_sink = nullptr;
    QTimer *m_videoTimeout = nullptr;
};

#include "ui/thumbnailcache.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPointer>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#ifdef VELIX_HAS_MULTIMEDIA
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

#include "ui/localmediaserver.h"

namespace {

constexpr int kMaxImageJobs = 2;     // 同时在后台读几张图
constexpr int kVideoTimeoutMs = 15000;  // 在线视频可能慢；超过就算生成不了

QImage scaledThumb(const QImage &image)
{
    if (image.isNull())
        return {};
    if (image.width() <= ThumbnailCache::kSize && image.height() <= ThumbnailCache::kSize)
        return image.convertToFormat(QImage::Format_RGB32);
    return image.scaled(ThumbnailCache::kSize, ThumbnailCache::kSize, Qt::KeepAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGB32);
}

} // namespace

ThumbnailCache *ThumbnailCache::instance()
{
    static QPointer<ThumbnailCache> cache;
    if (!cache)
        cache = new ThumbnailCache(qApp);
    return cache;
}

ThumbnailCache::ThumbnailCache(QObject *parent) : QObject(parent)
{
    m_memory.setMaxCost(96 * 1024);  // 按 KB 算，大约 96 MB
}

ThumbnailCache::~ThumbnailCache() = default;

ThumbnailCache::Kind ThumbnailCache::kindOf(const QString &fileName)
{
    static const QSet<QString> images = {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tif", "tiff", "ico", "svg"};
    static const QSet<QString> videos = {"mp4", "m4v", "mov", "webm", "mkv", "avi", "ogv", "ts", "flv", "wmv", "3gp", "mpg", "mpeg"};
    const QString suffix = QFileInfo(fileName).suffix().toLower();
    if (images.contains(suffix))
        return Kind::Image;
    if (videos.contains(suffix))
        return Kind::Video;
    return Kind::None;
}

QString ThumbnailCache::keyOf(const QString &path, const QString &remote)
{
    const QFileInfo info(path);
    QString source;
    if (!path.isEmpty() && info.exists())
        source = QStringLiteral("file:%1|%2|%3").arg(info.absoluteFilePath()).arg(info.size())
                     .arg(info.lastModified().toMSecsSinceEpoch());
    else if (!remote.isEmpty())
        source = QStringLiteral("remote:") + remote;
    else
        return {};
    return QString::fromLatin1(QCryptographicHash::hash(source.toUtf8(), QCryptographicHash::Sha1).toHex());
}

QString ThumbnailCache::cacheDir() const
{
    if (!m_cacheDir.isEmpty())
        return m_cacheDir;
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/thumbnails");
}

QString ThumbnailCache::cacheFile(const QString &key) const
{
    return cacheDir() + QLatin1Char('/') + key + QStringLiteral(".jpg");
}

QImage ThumbnailCache::thumbnail(const QString &path, const QString &remote)
{
    const QString name = path.isEmpty() ? remote : path;
    const Kind kind = kindOf(name);
    if (kind == Kind::None)
        return {};
    const bool local = !path.isEmpty() && QFileInfo::exists(path);
    if (!local && (remote.isEmpty() || kind != Kind::Video))
        return {};  // 没下载的在线图片不在线读(图片控件里也只能看本机的)；以后下载了再生成
    const QString key = keyOf(path, remote);
    if (key.isEmpty())
        return {};
    if (const QImage *image = m_memory.object(key))
        return *image;
    if (m_failed.contains(key))
        return {};
    enqueue({key, local ? path : QString(), remote, kind});
    return {};
}

void ThumbnailCache::enqueue(const Job &job)
{
    if (m_queued.contains(job.key)) {
        // 已经在排队：挪到最后(最先做)，滚到哪儿先出哪儿
        for (int i = 0; i < m_queue.size(); ++i) {
            if (m_queue.at(i).key == job.key) {
                m_queue.move(i, m_queue.size() - 1);
                break;
            }
        }
        return;
    }
    m_queued.insert(job.key);
    m_queue.append(job);
    pump();
}

// 先在后台看缓存目录里有没有；图片没有就在后台直接生成。视频没有的转去解码(一次一个)
void ThumbnailCache::pump()
{
    while (m_imageJobs < kMaxImageJobs && !m_queue.isEmpty()) {
        // 视频正在解码时，排着的视频先不出队(只是读缓存的话也行，但简单起见按顺序来)
        int pick = int(m_queue.size()) - 1;
        if (m_videoBusy) {
            while (pick >= 0 && m_queue.at(pick).kind == Kind::Video)
                --pick;
            if (pick < 0)
                return;
        }
        const Job job = m_queue.takeAt(pick);
        ++m_imageJobs;
        const QString file = cacheFile(job.key);
        const QString dir = cacheDir();
        QPointer<ThumbnailCache> self(this);
        QThreadPool::globalInstance()->start([self, job, file, dir] {
            QImage image;
            bool fromDisk = false;
            if (QFileInfo::exists(file)) {
                image.load(file);
                fromDisk = !image.isNull();
            }
            if (image.isNull() && job.kind == Kind::Image) {
                QImageReader reader(job.path);
                reader.setAutoTransform(true);  // 手机拍的照片按方向转正
                const QSize size = reader.size();
                if (size.isValid() && (size.width() > kSize * 2 || size.height() > kSize * 2))
                    reader.setScaledSize(size.scaled(kSize * 2, kSize * 2, Qt::KeepAspectRatio));  // 大图先粗缩，省内存
                image = scaledThumb(reader.read());
                if (!image.isNull()) {
                    QDir().mkpath(dir);
                    image.save(file, "JPG", 85);
                }
            }
            QMetaObject::invokeMethod(qApp, [self, job, image, fromDisk] {
                if (!self)
                    return;
                --self->m_imageJobs;
                if (image.isNull() && job.kind == Kind::Video) {
                    self->startVideo(job);
                } else {
                    self->finish(job.key, image, fromDisk);
                }
                self->pump();
            }, Qt::QueuedConnection);
        });
    }
}

void ThumbnailCache::finish(const QString &key, const QImage &image, bool)
{
    m_queued.remove(key);
    if (image.isNull()) {
        m_failed.insert(key);
    } else {
        m_memory.insert(key, new QImage(image), qMax<qsizetype>(1, image.sizeInBytes() / 1024));
    }
    emit ready(key);
}

void ThumbnailCache::startVideo(const Job &job)
{
#ifndef VELIX_HAS_MULTIMEDIA
    finish(job.key, {});
#else
    if (m_videoBusy) {  // 另一个正在解：放回队列等着
        m_queue.prepend(job);
        return;
    }
    if (!m_player) {
        m_player = new QMediaPlayer(this);
        m_sink = new QVideoSink(this);
        m_player->setVideoSink(m_sink);  // 不接音频输出：解的时候没有声音
        m_videoTimeout = new QTimer(this);
        m_videoTimeout->setSingleShot(true);
        connect(m_videoTimeout, &QTimer::timeout, this, [this] { videoDone({}); });
        connect(m_sink, &QVideoSink::videoFrameChanged, this, &ThumbnailCache::videoFrame);
        connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
            if (!m_videoBusy)
                return;
            if (status == QMediaPlayer::InvalidMedia) {
                videoDone({});
            } else if (status == QMediaPlayer::LoadedMedia && !m_videoSeeked) {
                m_videoSeeked = true;
                // 开头常是黑屏：取十分之一处(最多第 5 秒)的画面
                const qint64 duration = m_player->duration();
                m_videoTarget = duration > 3000 ? qMin<qint64>(duration / 10, 5000) : 0;
                if (m_videoTarget > 0)
                    m_player->setPosition(m_videoTarget);
                m_player->play();
            }
        });
        connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error error) {
            if (m_videoBusy && error != QMediaPlayer::NoError)
                videoDone({});
        });
    }
    m_videoBusy = true;
    m_videoKey = job.key;
    m_videoTarget = 0;
    m_videoSeeked = false;
    const QUrl url = !job.path.isEmpty() ? QUrl::fromLocalFile(job.path)
                                         : QUrl(LocalMediaServer::instance()->urlForRemote(job.remote));
    m_videoTimeout->start(kVideoTimeoutMs);
    m_player->setSource(url);
#endif
}

void ThumbnailCache::videoFrame(const QVideoFrame &frame)
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!m_videoBusy || !m_videoSeeked || !frame.isValid())
        return;
    if (m_videoTarget > 0 && frame.startTime() >= 0 && frame.startTime() / 1000 < m_videoTarget - 500)
        return;  // 跳过去之前解出来的
    const QImage image = frame.toImage();
    if (!image.isNull())
        videoDone(scaledThumb(image));
#else
    Q_UNUSED(frame);
#endif
}

void ThumbnailCache::videoDone(const QImage &image)
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!m_videoBusy)
        return;
    m_videoBusy = false;
    m_videoTimeout->stop();
    const QString key = m_videoKey;
    m_videoKey.clear();
    // 这里多半是在播放器自己的信号里：等它回到事件循环再停、再换下一个
    QTimer::singleShot(0, this, [this] {
        if (m_videoBusy)
            return;
        m_player->stop();
        m_player->setSource(QUrl());
        pump();
    });
    if (!image.isNull()) {
        QDir().mkpath(cacheDir());
        image.save(cacheFile(key), "JPG", 85);
    }
    finish(key, image);
#else
    Q_UNUSED(image);
#endif
}

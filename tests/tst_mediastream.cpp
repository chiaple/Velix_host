// 视频在线播放(#10)：本机媒体服务把在线文件按浏览器要的段转出去(不先下载)。
// 在线位置用一个本机文件夹(LocalDirRemote)代替，经后台线程按段读
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include "comm/remotefs.h"
#include "comm/smbremote.h"
#include "ui/localmediaserver.h"

class TestMediaStream : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void rangeRequests();
    void unknownConnection();
    void cachesRemoteBlocks();

private:
    QTemporaryDir m_dir;
    QByteArray m_content;
    QNetworkAccessManager m_net;

    QNetworkReply *get(const QString &url, const QByteArray &range = QByteArray(), const QByteArray &verb = "GET")
    {
        QNetworkRequest request{QUrl(url)};
        if (!range.isEmpty())
            request.setRawHeader("Range", range);
        QNetworkReply *reply = m_net.sendCustomRequest(request, verb);
        QEventLoop loop;
        connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        return reply;
    }
};

void TestMediaStream::initTestCase()
{
    // 3.5 MB：要分好几块读
    m_content.resize(3 * 1024 * 1024 + 512 * 1024);
    for (int i = 0; i < m_content.size(); ++i)
        m_content[i] = char((i * 7 + i / 1000) & 0xff);
    QFile file(m_dir.filePath("视频.mp4"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(m_content);
    file.close();
    const QString root = m_dir.path();
    LocalMediaServer::instance()->setRemoteOpener([root](const QString &id, QObject *parent) -> RemoteFs * {
        if (id != QLatin1String("c1"))
            return nullptr;
        return new ThreadedRemoteFs([root] { return std::unique_ptr<BlockingRemote>(new LocalDirRemote(root)); }, parent);
    });
}

void TestMediaStream::rangeRequests()
{
    const QString url = LocalMediaServer::instance()->urlForRemote(QStringLiteral("c1:/视频.mp4"));
    QVERIFY(!url.isEmpty());
    QCOMPARE(LocalMediaServer::instance()->urlForRemote(QStringLiteral("c1:/视频.mp4")), url);  // 同一个文件同一个地址

    std::unique_ptr<QNetworkReply> whole(get(url));
    QCOMPARE(whole->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
    QCOMPARE(whole->rawHeader("Content-Type"), QByteArray("video/mp4"));
    QCOMPARE(whole->readAll(), m_content);

    // 跳到中间：跨块
    std::unique_ptr<QNetworkReply> part(get(url, "bytes=1000000-2500000"));
    QCOMPARE(part->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 206);
    QCOMPARE(part->rawHeader("Content-Range"),
             "bytes 1000000-2500000/" + QByteArray::number(m_content.size()));
    QCOMPARE(part->readAll(), m_content.mid(1000000, 1500001));

    // 最后 10 字节、开放结尾
    std::unique_ptr<QNetworkReply> tail(get(url, "bytes=-10"));
    QCOMPARE(tail->readAll(), m_content.right(10));
    std::unique_ptr<QNetworkReply> open(get(url, "bytes=3600000-"));
    QCOMPARE(open->readAll(), m_content.mid(3600000));

    // 超出范围
    std::unique_ptr<QNetworkReply> beyond(get(url, "bytes=99999999-"));
    QCOMPARE(beyond->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 416);

    std::unique_ptr<QNetworkReply> head(get(url, QByteArray(), "HEAD"));
    QCOMPARE(head->header(QNetworkRequest::ContentLengthHeader).toLongLong(), qint64(m_content.size()));
}

void TestMediaStream::unknownConnection()
{
    std::unique_ptr<QNetworkReply> missing(get(LocalMediaServer::instance()->urlForRemote(QStringLiteral("c2:/a.mp4"))));
    QCOMPARE(missing->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
    std::unique_ptr<QNetworkReply> noFile(get(LocalMediaServer::instance()->urlForRemote(QStringLiteral("c1:/没有.mp4"))));
    QCOMPARE(noFile->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 404);
    QVERIFY(LocalMediaServer::instance()->urlForRemote(QStringLiteral("不合法")).isEmpty());
}

void TestMediaStream::cachesRemoteBlocks()
{
    auto reads = std::make_shared<std::atomic_int>(0);
    class CountingRemote : public LocalDirRemote
    {
    public:
        CountingRemote(const QString &root, std::shared_ptr<std::atomic_int> counter)
            : LocalDirRemote(root), m_counter(std::move(counter)) {}
        bool read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
                  QString *error) override
        {
            m_counter->fetch_add(1);
            return LocalDirRemote::read(path, offset, length, data, total, error);
        }
    private:
        std::shared_ptr<std::atomic_int> m_counter;
    };

    const QString root = m_dir.path();
    LocalMediaServer::instance()->setRemoteOpener([root, reads](const QString &id, QObject *parent) -> RemoteFs * {
        if (id != QLatin1String("c_cache"))
            return nullptr;
        return new ThreadedRemoteFs([root, reads] {
            return std::unique_ptr<BlockingRemote>(new CountingRemote(root, reads));
        }, parent);
    });
    const QString url = LocalMediaServer::instance()->urlForRemote(QStringLiteral("c_cache:/视频.mp4"));
    std::unique_ptr<QNetworkReply> first(get(url));
    QCOMPARE(first->readAll(), m_content);
    const int readsAfterFirst = reads->load();
    QVERIFY(readsAfterFirst > 0);

    // 3.5 MB 全部在 24 MB 缓存内：再次读取整文件或任意片段不该再发远端读取
    std::unique_ptr<QNetworkReply> second(get(url, "bytes=500000-2200000"));
    QCOMPARE(second->readAll(), m_content.mid(500000, 1700001));
    QCOMPARE(reads->load(), readsAfterFirst);
}

QTEST_MAIN(TestMediaStream)
#include "tst_mediastream.moc"

// VXIM 图像帧：打包 / 解析 / 各格式解成图片；混在文字、JustFloat 里自动分出来；
// 分几批收到、数据里碰巧有 JustFloat 帧尾、校验不对、帧头像但尺寸不对
#include <QBuffer>
#include <QSignalSpy>
#include <QTest>

#include "comm/imageframeparser.h"
#include "comm/streamdecoder.h"

class TestImageFrame : public QObject
{
    Q_OBJECT
private slots:
    void encodeAndParse();
    void decodeFormats();
    void jpeg();
    void partialAndBadFrames();
    void mixedStream();
    void splitAcrossFeeds();
};

static ImageFrame gray(int width, int height, int id = 0)
{
    ImageFrame frame;
    frame.format = ImageFrame::Format::Gray8;
    frame.id = id;
    frame.width = width;
    frame.height = height;
    for (int i = 0; i < width * height; ++i)
        frame.data.append(char(i * 7));
    return frame;
}

static QByteArray justFloat(std::initializer_list<float> values)
{
    QByteArray bytes;
    for (float v : values)
        bytes.append(reinterpret_cast<const char *>(&v), 4);
    return bytes + QByteArray("\x00\x00\x80\x7f", 4);
}

void TestImageFrame::encodeAndParse()
{
    const ImageFrame frame = gray(5, 3, 7);
    const QByteArray bytes = frame.encode();
    QCOMPARE(bytes.size(), 14 + 15 + 1);
    QVERIFY(bytes.startsWith("VXIM"));

    ImageFrameParser parser;
    const Match match = parser.probe(bytes);
    QCOMPARE(match.status, Match::Strong);
    QCOMPARE(match.length, bytes.size());
    const Message message = parser.take(bytes, match.length);
    QCOMPARE(message.kind, Message::Kind::Image);
    QCOMPARE(message.image.id, 7);
    QCOMPARE(message.image.width, 5);
    QCOMPARE(message.image.height, 3);
    QCOMPARE(message.image.data, frame.data);
}

void TestImageFrame::decodeFormats()
{
    // 灰度
    const QImage g = gray(5, 3).toImage();
    QCOMPARE(g.size(), QSize(5, 3));
    QCOMPARE(qGray(g.pixel(1, 0)), 7);
    QCOMPARE(qGray(g.pixel(0, 1)), 35);

    // RGB565：小端，纯红 0xF800、纯绿 0x07E0
    ImageFrame rgb565;
    rgb565.format = ImageFrame::Format::Rgb565;
    rgb565.width = 2;
    rgb565.height = 1;
    rgb565.data = QByteArray("\x00\xF8\xE0\x07", 4);
    const QImage c = rgb565.toImage();
    QCOMPARE(QColor(c.pixel(0, 0)), QColor(255, 0, 0));
    QCOMPARE(QColor(c.pixel(1, 0)).green(), 255);

    // RGB888
    ImageFrame rgb888;
    rgb888.format = ImageFrame::Format::Rgb888;
    rgb888.width = 1;
    rgb888.height = 2;
    rgb888.data = QByteArray("\x10\x20\x30\xFF\x00\x80", 6);
    const QImage d = rgb888.toImage();
    QCOMPARE(QColor(d.pixel(0, 0)), QColor(0x10, 0x20, 0x30));
    QCOMPARE(QColor(d.pixel(0, 1)), QColor(0xFF, 0x00, 0x80));

    // 二值：10 个像素一行占 2 字节，高位在前，1 = 白
    ImageFrame binary;
    binary.format = ImageFrame::Format::Binary;
    binary.width = 10;
    binary.height = 1;
    binary.data = QByteArray("\x80\x40", 2);  // 第 0 个和第 9 个是白的
    const QImage b = binary.toImage();
    QCOMPARE(QColor(b.pixel(0, 0)), QColor(Qt::white));
    QCOMPARE(QColor(b.pixel(1, 0)), QColor(Qt::black));
    QCOMPARE(QColor(b.pixel(9, 0)), QColor(Qt::white));
    QCOMPARE(ImageFrame::expectedBytes(ImageFrame::Format::Binary, 10, 3), 6);
}

void TestImageFrame::jpeg()
{
    QImage source(16, 8, QImage::Format_RGB32);
    source.fill(QColor(200, 30, 30));
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(source.save(&buffer, "JPG"));
    ImageFrame frame;
    frame.format = ImageFrame::Format::Jpeg;
    frame.width = 16;
    frame.height = 8;
    frame.data = buffer.data();

    ImageFrameParser parser;
    const QByteArray bytes = frame.encode();
    QCOMPARE(parser.probe(bytes).status, Match::Strong);
    const QImage decoded = parser.take(bytes, bytes.size()).image.toImage();
    QCOMPARE(decoded.size(), QSize(16, 8));
    QVERIFY(QColor(decoded.pixel(8, 4)).red() > 150);
}

void TestImageFrame::partialAndBadFrames()
{
    ImageFrameParser parser;
    const QByteArray bytes = gray(4, 4).encode();
    // 只收到一部分：帧头开头、帧头中间、数据中间都是「还要更多」
    QCOMPARE(parser.probe(bytes.left(2)).status, Match::NeedMore);
    QCOMPARE(parser.probe(bytes.left(9)).status, Match::NeedMore);
    QCOMPARE(parser.probe(bytes.left(bytes.size() - 1)).status, Match::NeedMore);
    // 不是 VXIM、格式不认识、长度跟尺寸对不上：都不认
    QCOMPARE(parser.probe(QByteArray("VXIL")).status, Match::NoMatch);
    QByteArray badFormat = bytes;
    badFormat[4] = char(9);
    QCOMPARE(parser.probe(badFormat).status, Match::NoMatch);
    QByteArray badLength = bytes;
    badLength[10] = char(17);
    QCOMPARE(parser.probe(badLength).status, Match::NoMatch);
    // 校验不对：整帧吃掉，算丢弃
    QByteArray badSum = bytes;
    badSum[bytes.size() - 1] = char(bytes.back() + 1);
    QCOMPARE(parser.probe(badSum).status, Match::Strong);
    QCOMPARE(parser.take(badSum, badSum.size()).kind, Message::Kind::Discarded);
}

void TestImageFrame::mixedStream()
{
    StreamDecoder decoder;
    QSignalSpy images(&decoder, &StreamDecoder::imageReceived);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);

    // 图像数据里故意放一段 JustFloat 的帧尾：不能被当成波形截走
    ImageFrame tricky = gray(8, 2, 3);
    tricky.data.replace(4, 4, QByteArray("\x00\x00\x80\x7f", 4));
    const QByteArray stream = QByteArray("Velix 你好\r\n") + justFloat({1, 2}) + justFloat({3, 4}) + justFloat({5, 6})
                              + tricky.encode() + justFloat({7, 8}) + QByteArray("OK\r\n");
    decoder.feed(stream);
    QCOMPARE(images.size(), 1);
    const ImageFrame got = images[0][0].value<ImageFrame>();
    QCOMPARE(got.id, 3);
    QCOMPARE(got.data, tricky.data);
    QCOMPARE(texts.size(), 2);
    QCOMPARE(texts[1][0].toString(), QStringLiteral("OK"));
    int frameCount = 0;
    for (const QList<QVariant> &call : frames)
        frameCount += int(call[0].value<QList<QList<float>>>().size());
    QCOMPARE(frameCount, 4);
    QCOMPARE(decoder.stats().unknownBytes, 0);
}

void TestImageFrame::splitAcrossFeeds()
{
    // 一张图分好几批收到(串口一次只来几十个字节)，中间那批里有 JustFloat 帧尾
    StreamDecoder decoder;
    QSignalSpy images(&decoder, &StreamDecoder::imageReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    ImageFrame frame = gray(32, 4);
    frame.data.replace(40, 4, QByteArray("\x00\x00\x80\x7f", 4));
    const QByteArray bytes = justFloat({1}) + justFloat({2}) + justFloat({3}) + frame.encode();
    for (qsizetype i = 0; i < bytes.size(); i += 13)
        decoder.feed(QByteArrayView(bytes).mid(i, 13));
    QCOMPARE(images.size(), 1);
    QCOMPARE(images[0][0].value<ImageFrame>().data, frame.data);
    QCOMPARE(decoder.stats().unknownBytes, 0);
}

QTEST_MAIN(TestImageFrame)
#include "tst_imageframe.moc"

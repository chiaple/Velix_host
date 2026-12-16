#include "ui/videotile.h"

#include <cmath>

#include "comm/remotefs.h"
#include "data/remoteconnections.h"
#include "data/filestore.h"
#include <QDialogButtonBox>
#include "ui/glass.h"
#include "ui/localmediaserver.h"
#include "ui/theme.h"

#include <QActionGroup>
#include <QComboBox>
#include <QCoreApplication>
#include <QDebug>
#include <algorithm>
#include <QDateTime>
#include <QDir>
#include <QLocale>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMutex>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QStyledItemDelegate>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#endif

#ifdef VELIX_HAS_MULTIMEDIA
#include <QAudioOutput>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

namespace {

// 只在字形边缘描线，双语字幕之间和文字四周都能看到画面。
class SubtitleLabel final : public QLabel
{
public:
    using QLabel::QLabel;

protected:
    void paintEvent(QPaintEvent *) override
    {
        // 同一句会随画面刷新很多次，只在文字、布局或屏幕缩放变化时重新描边。
        const auto dpr = devicePixelRatioF();
        if (m_text != text() || m_area != contentsRect() || m_font != font()
            || m_image.size() != size() * dpr || m_image.devicePixelRatio() != dpr) {
            m_text = text();
            m_area = contentsRect();
            m_font = font();
            m_image = QPixmap(size() * dpr);
            m_image.setDevicePixelRatio(dpr);
            m_image.fill(Qt::transparent);
            renderCaption();
        }
        QPainter(this).drawPixmap(0, 0, m_image);
    }

private:
    QString m_text;
    QFont m_font;
    QRect m_area;
    QPixmap m_image;

    void renderCaption()
    {
        QPainter painter(&m_image);
        painter.setFont(m_font);
        painter.setRenderHint(QPainter::TextAntialiasing);
        const int flags = Qt::AlignCenter | Qt::TextWordWrap;
        const auto area = QRectF(contentsRect());
        const qreal edge = qBound(1.0, font().pixelSize() / 20.0, 2.0);
        painter.setPen(QColor(0, 0, 0, 220));
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                if (dx || dy)
                    painter.drawText(area.translated(edge * dx, edge * dy), flags, text());
        painter.setPen(Qt::white);
        painter.drawText(area, flags, text());
    }
};

constexpr int kPositionLimit = 50;
constexpr qint64 kFrameStepMs = 33;  // 约 1/30 秒

QString formatTime(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 total = ms / 1000;
    const qint64 h = total / 3600, m = (total / 60) % 60, s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

// 进度条：点哪里跳到哪里(默认的 QSlider 点一下只走一页)。先把把手挪到鼠标下，再照常按住拖动
class SeekSlider : public QSlider
{
public:
    using QSlider::QSlider;

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            QStyleOptionSlider option;
            initStyleOption(&option);
            const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
            if (!handle.contains(event->position().toPoint())) {
                const int span = qMax(1, width() - handle.width());
                const int x = qBound(0, int(event->position().x()) - handle.width() / 2, span);
                setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), x, span));
            }
        }
        QSlider::mousePressEvent(event);
    }
};

} // namespace

// 后台转换的共享状态。播放器线程放进最新一帧，后台线程转成缩放好的图，界面线程拿去画。
// 只留最新一帧：转换跟不上时跳过中间的帧，不积压
struct VideoFrameState
{
    QMutex mutex;
    // 这个控件专用的转换线程(一条，不会闲久了退出)。QVideoFrame::toImage 第一次在某条线程上用时要先准备
    // GPU 转换(macOS 上是 Metal)，要花一点时间；用全局线程池的话线程闲 30 秒就退出、下次换条新线程，
    // 刚开始播和暂停一会儿再播都会卡一下。控件建好时先拿一张小空白帧转一次，把准备工作做在前面
    QThreadPool *converter = nullptr;
#ifdef VELIX_HAS_MULTIMEDIA
    QVideoFrame pending;
    QVideoFrame last;
    QVideoFrame guiPending;
    std::function<void(const QVideoFrame &)> guiConvert;  // 界面线程上调用：后台转帧失败时回退
#endif
    QImage pendingImage;
    QImage lastImage;
    bool busy = false;
    bool posted = false;
    bool guiPosted = false;
    bool convertOnGuiThread = false;
    bool loggedNullFrame = false;
    QSize target;  // 设备像素
    qreal dpr = 1.0;
    bool cover = false;
    bool mirror = false;
    QImage image;       // 缩放好的画面
    QSize sourceSize;   // 视频本身的大小(转过方向)
    // 上下的毛玻璃：控制栏显示时才算。高度是从画面区的上 / 下边往里多少(设备像素)
    bool glass = false;
    int glassTop = 0;
    int glassBottom = 0;
    QImage topGlass;     // 画面最上面 topGlass.height() 行的模糊层(带渐变透明度)
    QImage bottomGlass;  // 画面最下面几行的
    // 选择视频时按钮那一栏周围的毛玻璃：选视频的遮罩显示时才算(逻辑像素)
    bool picker = false;
    QSize pickerSize;
    QRect pickerAround;
    QColor pickerTint;
    QImage pickerLayer;
    QPoint pickerOffset;
    QPointer<VideoTile> owner;
    std::function<void()> deliver;  // 界面线程上调用
};

// 画面：底色 + 居中的一张图
class VideoSurface : public QWidget
{
public:
    explicit VideoSurface(QWidget *parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("videoSurface"));
        setMouseTracking(true);
        setFocusPolicy(Qt::ClickFocus);
        setAcceptDrops(true);
    }
    QImage image;
    QImage topGlass;
    QImage bottomGlass;
    double glassOpacity = 0;  // 0 ~ 1，跟控制栏一起淡入淡出
    int glassTop = 64;        // 上下毛玻璃的高度(逻辑像素)
    int glassBottom = 120;
    QString placeholder;
    QString busyText;  // 非空时在画面中央画加载圈和这行字(在线视频打开、缓冲时)
    int busyAngle = 0;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        // 有视频时画面外(上下或左右留的边)是视频的底色；还没选视频时什么都不画，透出控件本身的背景
        if (!image.isNull())
            painter.fillRect(rect(), Theme::color(QStringLiteral("videoBackdrop")));
        if (!image.isNull()) {
            const qreal dpr = image.devicePixelRatio();
            const QSizeF size = QSizeF(image.size()) / dpr;
            const QPointF origin((width() - size.width()) / 2.0, (height() - size.height()) / 2.0);
            painter.drawImage(origin, image);
            if (glassOpacity > 0) {
                painter.setOpacity(glassOpacity);
                if (!topGlass.isNull())
                    painter.drawImage(origin, topGlass);
                if (!bottomGlass.isNull())
                    painter.drawImage(QPointF(origin.x(), origin.y() + size.height() - bottomGlass.deviceIndependentSize().height()), bottomGlass);
                painter.setOpacity(1);
            }
        }
        if (glassOpacity > 0) {
            // 毛玻璃的底色：控件的底色，越往画面中间越淡(按缓动曲线变，看不出从哪儿开始)
            QColor tint = Theme::color(QStringLiteral("tileBg"));
            tint.setAlpha(255);
            static const double stops[][2] = {{0, 0.58}, {0.19, 0.55}, {0.34, 0.49}, {0.47, 0.41}, {0.58, 0.32},
                                              {0.68, 0.23}, {0.77, 0.15}, {0.85, 0.08}, {0.93, 0.03}, {1, 0}};
            auto band = [&](int y0, int y1) {
                QLinearGradient gradient(0, y0, 0, y1);
                for (const auto &stop : stops) {
                    QColor c = tint;
                    c.setAlphaF(float(stop[1] * glassOpacity));
                    gradient.setColorAt(stop[0], c);
                }
                painter.fillRect(QRect(0, qMin(y0, y1), width(), qAbs(y1 - y0)), gradient);
            };
            band(0, glassTop);
            band(height(), height() - glassBottom);
        }
        else if (!placeholder.isEmpty() && busyText.isEmpty()) {
            painter.setPen(Theme::color(QStringLiteral("mutedText")));
            painter.drawText(rect(), Qt::AlignCenter, placeholder);
        }
        if (!busyText.isEmpty())
            paintBusy(painter);
    }

private:
    void paintBusy(QPainter &painter)
    {
        painter.setRenderHint(QPainter::Antialiasing);
        const QFontMetrics metrics(font());
        const int radius = 13;
        const int textWidth = metrics.horizontalAdvance(busyText);
        const QSize box(qMax(textWidth + 36, 120), radius * 2 + metrics.height() + 40);
        const QRectF frame(QPointF((width() - box.width()) / 2.0, (height() - box.height()) / 2.0), box);
        QColor background = Theme::color(QStringLiteral("tileBg"));
        background.setAlphaF(0.82f);
        painter.setPen(Qt::NoPen);
        painter.setBrush(background);
        painter.drawRoundedRect(frame, 10, 10);
        const QRectF ring(frame.center().x() - radius, frame.top() + 16, radius * 2, radius * 2);
        QColor track = Theme::color(QStringLiteral("mutedText"));
        track.setAlphaF(0.25f);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(track, 3));
        painter.drawEllipse(ring);
        painter.setPen(QPen(Theme::color(QStringLiteral("accent")), 3, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(ring, -busyAngle * 16, 100 * 16);
        painter.setPen(Theme::color(QStringLiteral("text")));
        painter.drawText(QRectF(frame.left(), ring.bottom() + 8, frame.width(), metrics.height()), Qt::AlignCenter, busyText);
    }
};

// 底部控制栏：本身透明，衬在下面的毛玻璃由画面那层画
class VideoControlBar : public QWidget
{
public:
    explicit VideoControlBar(QWidget *parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("videoControlBar"));
        setMouseTracking(true);
    }
};

bool VideoTile::isLegacyType(const QString &type)
{
    return type == legacyTypeName() || type == QLatin1String("custom:video-player");
}

bool VideoTile::isVideoFileName(const QString &name)
{
    static const QStringList suffixes = {QStringLiteral("mp4"), QStringLiteral("m4v"), QStringLiteral("mov"),
                                         QStringLiteral("webm"), QStringLiteral("mkv"), QStringLiteral("avi"),
                                         QStringLiteral("ogv"), QStringLiteral("m3u8"), QStringLiteral("ts"),
                                         QStringLiteral("flv"), QStringLiteral("wmv")};
    return suffixes.contains(QFileInfo(name).suffix().toLower());
}

QImage VideoTile::scaleFrame(const QImage &frame, const QSize &target, bool cover, bool mirror)
{
    if (frame.isNull() || target.isEmpty())
        return {};
    QImage scaled = frame.scaled(target, cover ? Qt::KeepAspectRatioByExpanding : Qt::KeepAspectRatio,
                                 Qt::SmoothTransformation);
    if (cover && (scaled.width() > target.width() || scaled.height() > target.height())) {
        // 铺满：多出来的裁掉，只留中间
        const QRect crop((scaled.width() - target.width()) / 2, (scaled.height() - target.height()) / 2,
                         qMin(scaled.width(), target.width()), qMin(scaled.height(), target.height()));
        scaled = scaled.copy(crop);
    }
    if (mirror)
        scaled = scaled.flipped(Qt::Horizontal);
    if (scaled.format() != QImage::Format_RGB32 && scaled.format() != QImage::Format_ARGB32_Premultiplied)
        scaled = scaled.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    return scaled;
}

// 渐进毛玻璃的模糊、分层在 ui/glass.cpp 里(参数表顶上那条也用同一套)

// 选择视频的遮罩：按钮和列表周围一圈渐进毛玻璃(VideoTile::pickerGlass)。跟控制栏上下那条一样由后台线程
// 每帧重算，片子在放时毛玻璃跟着画面动；这里只画算好的一层。还没有画面时什么都不画，透出控件本身的背景
class VideoPicker : public QWidget
{
public:
    explicit VideoPicker(QWidget *parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("videoPicker"));
    }

    QWidget *content = nullptr;  // 按钮和列表那一栏：毛玻璃围着它

    void setLayer(const QImage &layer, const QPoint &offset)
    {
        if (layer.cacheKey() == m_layer.cacheKey() && offset == m_offset)
            return;
        m_layer = layer;
        m_offset = offset;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (m_layer.isNull())
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(QRect(m_offset, m_layer.deviceIndependentSize().toSize()), m_layer);
    }

private:
    QImage m_layer;  // 设备像素比 = 合成时的缩放(逻辑分辨率或一半)
    QPoint m_offset;
};

namespace {

// 毛玻璃从按钮和列表往外 extent 像素渐渐消失(前 kPickerPad 像素是按钮和毛玻璃边缘之间留的空)。
// extent 最多 kPickerMaxExtent，控件小时按控件大小缩短：四周总要留出一圈清楚的画面，不然看着整块都糊了
constexpr int kPickerPad = 16;
constexpr int kPickerMaxExtent = 120;

// 往外的渐变：d 是离按钮那一栏多远(占 extent 的比例)，0 ~ full 完全显示，到 gone 消失，中间按缓动曲线过渡。
// 横、竖各一条渐变相乘，四个角是圆的。box、image 的坐标都以 origin 为原点
void applyFalloff(QImage &image, QRectF box, int extent, double full, double gone, double strength = 1.0)
{
    auto gradient = [&](double from, double to, bool horizontal, double scale) {
        const double start = from - extent, total = (to - from) + 2.0 * extent;
        QLinearGradient g = horizontal ? QLinearGradient(start, 0, start + total, 0) : QLinearGradient(0, start, 0, start + total);
        auto set = [&](double d, double alpha) {  // d：离边多远(占 extent 的比例)，两边对称
            QColor c(0, 0, 0);
            c.setAlphaF(float(qBound(0.0, alpha * scale, 1.0)));
            const double offset = (1.0 - d) * extent / total;
            g.setColorAt(offset, c);
            g.setColorAt(1.0 - offset, c);
        };
        set(1.0, 0.0);
        const int steps = 16;  // 段数少了深色底上看得出一圈圈的
        for (int i = 0; i <= steps; ++i) {
            const double t = double(i) / steps;
            set(gone - (gone - full) * t, t * t * (3 - 2 * t));
        }
        set(0.0, 1.0);
        return g;
    };
    QPainter mask(&image);
    mask.setCompositionMode(QPainter::CompositionMode_DestinationIn);
    mask.fillRect(image.rect(), gradient(box.left(), box.right(), true, strength));  // 深浅在这一条里
    mask.fillRect(image.rect(), gradient(box.top(), box.bottom(), false, 1.0));
}

} // namespace

// 按逻辑分辨率合成(Retina 上像素少四分之三)：毛玻璃本来就是模糊的，放大画看不出区别。
// 只算毛玻璃盖得到的那一块(按钮那一栏往外 extent)，外面本来就完全透明
QImage VideoTile::pickerGlass(const QImage &frame, const QSize &size, const QRect &around, const QColor &tint, QPoint *offset)
{
    if (frame.isNull() || size.isEmpty())
        return {};
    const QRect box = around.adjusted(-kPickerPad, -kPickerPad, kPickerPad, kPickerPad);
    const int extent = qBound(40, int(qMin(size.width(), size.height()) * 0.18), kPickerMaxExtent);
    const QRect region = box.adjusted(-extent, -extent, extent, extent) & QRect(QPoint(), size);
    if (region.isEmpty())
        return {};
    if (offset)
        *offset = region.topLeft();
    // 毛玻璃大时按一半分辨率算(本来就是模糊的，看不出区别)，每帧省下四分之三的时间
    const qreal scale = qint64(region.width()) * region.height() > 250000 ? 0.5 : 1.0;
    const qreal dpr = frame.devicePixelRatio();
    const QSize frameSize = (QSizeF(frame.size()) / dpr).toSize();
    // 画面在控件里居中；换到 region 的坐标
    const QPoint origin = QPoint((size.width() - frameSize.width()) / 2, (size.height() - frameSize.height()) / 2)
                          - region.topLeft();
    const QRectF localBox(QRectF(box).translated(-region.topLeft()).topLeft() * scale,
                          QSizeF(box.size()) * scale);
    // 只取 region 附近那一块画面(多留一点，边上模糊不会缺一截)，先裁再缩：不用每帧缩整幅画面
    const QRect sourceRect = QRect(-origin, region.size()).adjusted(-32, -32, 32, 32) & QRect(QPoint(), frameSize);
    if (sourceRect.isEmpty())
        return {};
    const QRect deviceRect(QPoint(qRound(sourceRect.x() * dpr), qRound(sourceRect.y() * dpr)),
                           QSize(qRound(sourceRect.width() * dpr), qRound(sourceRect.height() * dpr)));
    QImage source = frame.copy(deviceRect & frame.rect())
                        .scaled((QSizeF(sourceRect.size()) * scale).toSize(), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    source.setDevicePixelRatio(1.0);
    const QPoint sourceAt = ((origin + sourceRect.topLeft()) * scale);
    const int workExtent = qRound(extent * scale);

    QImage layer((QSizeF(region.size()) * scale).toSize(), QImage::Format_ARGB32_Premultiplied);
    layer.fill(Qt::transparent);
    QPainter painter(&layer);
    // 跟控制栏的毛玻璃同样几层：模糊半径(逻辑像素)、完全显示到哪、到哪消失
    static const double layers[][3] = {{2, 0.70, 1.00}, {4, 0.52, 0.86}, {8, 0.36, 0.72}, {14, 0.22, 0.58}};
    for (const auto &spec : layers) {
        QImage blur(layer.size(), QImage::Format_ARGB32_Premultiplied);
        blur.fill(Qt::transparent);
        {
            QPainter p(&blur);
            p.drawImage(sourceAt, Glass::blurred(source, qMax(1.0, spec[0] * scale)));
        }
        applyFalloff(blur, localBox, workExtent, spec[1], spec[2]);
        painter.drawImage(0, 0, blur);
    }
    // 底色：按钮那一栏后面最深(0.45，比控制栏的淡一点，画面还透得出来)，往外渐渐变淡
    QColor solid = tint;
    solid.setAlpha(255);
    QImage shade(layer.size(), QImage::Format_ARGB32_Premultiplied);
    shade.fill(solid);
    applyFalloff(shade, localBox, workExtent, 0.0, 1.0, 0.45);
    painter.drawImage(0, 0, shade);
    painter.end();
    layer.setDevicePixelRatio(scale);  // 画的时候按逻辑大小 region.size() 摆
    return layer;
}

// 文件区视频列表的一行：圆角边框的小卡片，左边名字(太长省略)、右边大小 / 在线 / 缺失
class VideoFileDelegate : public QStyledItemDelegate
{
    Q_DECLARE_TR_FUNCTIONS(VideoTile)
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static constexpr int kGap = 4;  // 行与行之间
    static constexpr int kPlayingRole = Qt::UserRole + 2;
    static constexpr int kFavoriteRole = Qt::UserRole + 3;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return {0, option.fontMetrics.height() + 12 + kGap};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF card = QRectF(option.rect.adjusted(0, 0, -1, -kGap)).adjusted(0.5, 0.5, 0.5, 0.5);
        const bool enabled = index.flags() & Qt::ItemIsEnabled;
        const bool hover = enabled && (option.state & QStyle::State_MouseOver);
        const bool playing = index.data(kPlayingRole).toBool();  // 正在播放的：强调色边框、选中底色
        painter->setOpacity(enabled ? 1.0 : 0.45);
        painter->setPen(QPen(Theme::color(hover || playing ? QStringLiteral("accent") : QStringLiteral("buttonBorder")), 1));
        painter->setBrush(Theme::color(playing ? QStringLiteral("accentSoft") : QStringLiteral("buttonBg")));
        painter->drawRoundedRect(card, 7, 7);

        QRect text = option.rect.adjusted(9, 0, -9, -kGap);
        const QString meta = playing ? tr("正在播放 · %1").arg(index.data(Qt::UserRole + 1).toString())
                                     : index.data(Qt::UserRole + 1).toString();
        QFont metaFont = option.font;
        metaFont.setPointSizeF(option.font.pointSizeF() * 0.9);
        const int metaWidth = QFontMetrics(metaFont).horizontalAdvance(meta);
        painter->setFont(metaFont);
        painter->setPen(Theme::color(playing ? QStringLiteral("accent") : QStringLiteral("mutedText")));
        painter->drawText(text, Qt::AlignRight | Qt::AlignVCenter, meta);
        if (index.data(kFavoriteRole).toBool()) {  // 收藏了的：名字前面一颗星
            constexpr int star = 12;
            const QPixmap pixmap = Theme::icon(QStringLiteral("star-filled"), QStringLiteral("warning"), star)
                                       .pixmap(QSize(star, star), painter->device()->devicePixelRatioF());
            painter->drawPixmap(QPoint(text.left(), text.center().y() - star / 2 + 1), pixmap);
            text.setLeft(text.left() + star + 5);
        }
        QFont nameFont = option.font;
        nameFont.setWeight(playing ? QFont::DemiBold : QFont::Medium);
        painter->setFont(nameFont);
        painter->setPen(Theme::color(playing ? QStringLiteral("accent") : QStringLiteral("text")));
        const QRect nameRect = text.adjusted(0, 0, -(metaWidth + 10), 0);
        painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(nameFont).elidedText(index.data().toString(), Qt::ElideRight, nameRect.width()));
        painter->restore();
    }
};

// 渐进毛玻璃(跟原来网页版一样)：几层模糊程度不同的画面叠起来，每层只在离边缘一段距离内显示，
// 越靠边越模糊，往中间渐渐清楚。实现在 ui/glass.cpp，参数表顶上那条用的是同一套
QImage VideoTile::glassStrip(const QImage &strip, int extent, int skip, bool fromTop, qreal dpr)
{
    return Glass::progressive(strip, extent, skip, fromTop, dpr);
}

#ifdef VELIX_HAS_MULTIMEDIA
namespace {

void ensureWorkerComInitialized()
{
#ifdef Q_OS_WIN
    // Qt Multimedia 在 Windows 上转帧可能触发 D3D11 / DXGI / Media Foundation 的 COM 接口；
    // QThreadPool 工作线程默认未初始化 COM，在这里按线程初始化一次，退出时自动释放
    struct ComInit {
        bool ok = false;
        ComInit() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
        ~ComInit() { if (ok) CoUninitialize(); }
    };
    thread_local ComInit comInit;
    Q_UNUSED(comInit);
#endif
}

// 后台线程无法转帧时回退到界面线程调用 QVideoFrame::toImage()；只留最新一帧，不积压。调用方已持 state->mutex
void scheduleGuiConvert(const std::shared_ptr<VideoFrameState> &state, const QVideoFrame &frame)
{
    state->guiPending = frame;
    if (state->guiPosted || !state->guiConvert)
        return;
    state->guiPosted = true;
    QMetaObject::invokeMethod(qApp, [state] {
        QVideoFrame pending;
        std::function<void(const QVideoFrame &)> convert;
        {
            QMutexLocker lock(&state->mutex);
            state->guiPosted = false;
            pending = state->guiPending;
            state->guiPending = QVideoFrame();
            convert = state->guiConvert;
        }
        if (state->owner && convert && pending.isValid())
            convert(pending);
    }, Qt::QueuedConnection);
}

void convertFrames(const std::shared_ptr<VideoFrameState> &state)
{
    ensureWorkerComInitialized();
    for (;;) {
        QVideoFrame frame;
        QImage full;
        QSize target;
        qreal dpr;
        bool cover, mirror, glass, picker;
        int glassTop, glassBottom;
        QSize pickerSize;
        QRect pickerAround;
        QColor pickerTint;
        {
            QMutexLocker lock(&state->mutex);
            if (state->pendingImage.isNull() && !state->pending.isValid()) {
                state->busy = false;
                return;
            }
            full = state->pendingImage;
            state->pendingImage = QImage();
            frame = state->pending;
            state->pending = QVideoFrame();
            target = state->target;
            dpr = state->dpr;
            cover = state->cover;
            mirror = state->mirror;
            glass = state->glass;
            glassTop = state->glassTop;
            glassBottom = state->glassBottom;
            picker = state->picker;
            pickerSize = state->pickerSize;
            pickerAround = state->pickerAround;
            pickerTint = state->pickerTint;
        }
        if (full.isNull() && frame.isValid()) {
            full = frame.toImage();
            if (full.isNull()) {
                // 部分 Windows 显卡 / 驱动下后台线程调用 QVideoFrame::toImage() 会返回空图
                // （例如硬件纹理或 OpenGL 离屏上下文限制），自动切回主线程转图，缩放和毛玻璃仍在后台做
                bool shouldLog = false;
                {
                    QMutexLocker lock(&state->mutex);
                    state->convertOnGuiThread = true;
                    if (!state->loggedNullFrame) {
                        state->loggedNullFrame = true;
                        shouldLog = true;
                    }
                    scheduleGuiConvert(state, frame);
                }
                if (shouldLog) {
                    qWarning().noquote()
                        << QStringLiteral("视频播放器：后台线程转换画面失败（pixelFormat=%1, handleType=%2, size=%3x%4），自动切回主线程转换")
                               .arg(int(frame.pixelFormat()))
                               .arg(int(frame.handleType()))
                               .arg(frame.width())
                               .arg(frame.height());
                }
                continue;
            }
        }
        if (full.isNull())
            continue;
        QImage scaled = VideoTile::scaleFrame(full, target, cover, mirror);
        QImage top, bottom;
        if (glass && !scaled.isNull()) {
            const int skip = qMax(0, (target.height() - scaled.height()) / 2);
            const int topRows = qBound(0, glassTop - skip, scaled.height());
            const int bottomRows = qBound(0, glassBottom - skip, scaled.height());
            if (topRows > 0)
                top = VideoTile::glassStrip(scaled.copy(0, 0, scaled.width(), topRows), glassTop, skip, true, dpr);
            if (bottomRows > 0)
                bottom = VideoTile::glassStrip(scaled.copy(0, scaled.height() - bottomRows, scaled.width(), bottomRows),
                                               glassBottom, skip, false, dpr);
        }
        scaled.setDevicePixelRatio(dpr);
        QImage pickerLayer;
        QPoint pickerOffset;
        if (picker)
            pickerLayer = VideoTile::pickerGlass(scaled, pickerSize, pickerAround, pickerTint, &pickerOffset);
        QMutexLocker lock(&state->mutex);
        state->image = scaled;
        state->topGlass = top;
        state->bottomGlass = bottom;
        if (state->picker) {
            state->pickerLayer = pickerLayer;
            state->pickerOffset = pickerOffset;
        }
        state->sourceSize = full.size();
        if (!state->posted) {
            state->posted = true;
            QMetaObject::invokeMethod(qApp, [state] {
                std::function<void()> deliver;
                {
                    QMutexLocker inner(&state->mutex);
                    state->posted = false;
                    deliver = state->deliver;
                }
                if (state->owner && deliver)
                    deliver();
            }, Qt::QueuedConnection);
        }
    }
}

// 有新帧或者参数变了：没在转就开一个后台任务
void kick(const std::shared_ptr<VideoFrameState> &state)
{
    if (state->busy || (state->pendingImage.isNull() && !state->pending.isValid()))
        return;
    if (!state->converter)
        return;  // 控件正在删
    state->busy = true;
    state->converter->start([state] { convertFrames(state); });
}

// 暂停时尺寸 / 镜像 / 毛玻璃参数变了：拿最后一帧重新算。调用方已持 state->mutex
void reconvertLastFrame(const std::shared_ptr<VideoFrameState> &state)
{
    if (state->convertOnGuiThread) {
        if (state->pendingImage.isNull() && !state->lastImage.isNull())
            state->pendingImage = state->lastImage;
        else if (state->pendingImage.isNull() && state->last.isValid())
            scheduleGuiConvert(state, state->last);
    } else if (!state->pending.isValid() && state->last.isValid()) {
        state->pending = state->last;
    }
    kick(state);
}

} // namespace
#endif

VideoTile::VideoTile(const QString &title, FileStore *files, QWidget *parent)
    : Tile(title, parent)
    , m_files(files)
    , m_surface(new VideoSurface(this))
    , m_state(std::make_shared<VideoFrameState>())
{
    setContent(m_surface);
    m_surface->installEventFilter(this);
    m_state->owner = this;
    m_state->deliver = [this] { frameReady(); };
#ifdef VELIX_HAS_MULTIMEDIA
    m_state->guiConvert = [this](const QVideoFrame &frame) { convertFrameOnGuiThread(frame); };
#endif

    m_subtitle = new SubtitleLabel(m_surface);
    m_subtitle->setObjectName("videoSubtitle");
    m_subtitle->setTextFormat(Qt::PlainText);
    m_subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_subtitle->setAlignment(Qt::AlignCenter);
    m_subtitle->setWordWrap(true);
    m_subtitle->setStyleSheet(QStringLiteral("background: transparent; border: none; padding: 3px 8px;"));
    m_subtitle->hide();

    m_toast = new QLabel(m_surface);
    m_toast->setObjectName(QStringLiteral("videoToast"));
    m_toast->setAlignment(Qt::AlignCenter);
    m_toast->setWordWrap(true);
    m_toast->hide();
    m_toastTimer = new QTimer(this);
    m_toastTimer->setSingleShot(true);
    connect(m_toastTimer, &QTimer::timeout, m_toast, &QWidget::hide);

    // 加载圈：在线视频打开、缓冲要等一会儿；本地文件一般瞬间打开，等 300 ms 还没好才显示，免得一闪
    m_busySpin = new QTimer(this);
    m_busySpin->setInterval(33);
    connect(m_busySpin, &QTimer::timeout, this, [this] {
        m_surface->busyAngle = (m_surface->busyAngle + 12) % 360;
        m_surface->update();
    });
    m_busyDelay = new QTimer(this);
    m_busyDelay->setSingleShot(true);
    m_busyDelay->setInterval(300);
    connect(m_busyDelay, &QTimer::timeout, this, [this] {
        m_surface->busyText = m_pendingBusyText;
        m_busySpin->start();
        m_surface->update();
    });

    m_hideTimer = new QTimer(this);
    m_hideTimer->setSingleShot(true);
    m_hideTimer->setInterval(2500);
    connect(m_hideTimer, &QTimer::timeout, this, [this] {
#ifdef VELIX_HAS_MULTIMEDIA
        if (m_bar && m_player && m_player->playbackState() == QMediaPlayer::PlayingState && !m_seeking
            && !m_bar->underMouse() && !m_picker->isVisible())
            setChromeIdle(true);  // 播放中一会儿没动鼠标：控制栏、名称、✕ 一起淡出
#endif
    });

#ifdef VELIX_HAS_MULTIMEDIA
    m_converter = new QThreadPool(this);
    m_converter->setMaxThreadCount(1);
    m_converter->setExpiryTimeout(-1);
    m_state->converter = m_converter;
    const std::shared_ptr<VideoFrameState> state = m_state;
    m_converter->start([state] {
        ensureWorkerComInitialized();
        QVideoFrame warmup(QVideoFrameFormat(QSize(16, 16), QVideoFrameFormat::Format_NV12));
        if (warmup.map(QVideoFrame::WriteOnly)) {
            std::fill_n(warmup.bits(0), warmup.mappedBytes(0), uchar(16));
            std::fill_n(warmup.bits(1), warmup.mappedBytes(1), uchar(128));
            warmup.unmap();
        }
        if (warmup.toImage().isNull()) {
            QMutexLocker lock(&state->mutex);
            state->convertOnGuiThread = true;
        }
    });
    m_player = new QMediaPlayer(this);
    m_audio = new QAudioOutput(this);
    m_sink = new QVideoSink(this);
    m_player->setAudioOutput(m_audio);
    m_player->setVideoSink(m_sink);
    connect(m_sink, &QVideoSink::subtitleTextChanged, this, &VideoTile::updateSubtitle);
    if (!m_player->isAvailable()) {
        qWarning().noquote() << QStringLiteral("视频播放器：QMediaPlayer 不可用，未找到 Qt Multimedia 解码后端插件");
        m_surface->placeholder = tr("未找到视频解码后端，请检查 Qt Multimedia / FFmpeg 插件");
    }
    // 帧在播放器的线程里到：这里只记下最新一帧、叫后台线程去转，界面线程什么都不做
    connect(m_sink, &QVideoSink::videoFrameChanged, m_sink, [state](const QVideoFrame &frame) {
        if (!frame.isValid())
            return;
        QMutexLocker lock(&state->mutex);
        state->last = frame;
        if (state->convertOnGuiThread) {
            scheduleGuiConvert(state, frame);
        } else {
            state->pending = frame;
            kick(state);
        }
    }, Qt::DirectConnection);

    connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState playback) {
        updatePlayButton();
        if (playback == QMediaPlayer::PausedState)
            savePosition();
        if (playback == QMediaPlayer::PlayingState)
            scheduleHideControls();
        else
            showControls();
    });
    connect(m_player, &QMediaPlayer::durationChanged, this, [this] { updateTimeLabels(); });
    connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64) {
        if (m_subtitleTrack == -2)
            updateSubtitle();
        updateTimeLabels();
        if (m_player->playbackState() == QMediaPlayer::PlayingState
            && QDateTime::currentMSecsSinceEpoch() - m_lastPositionSave > 3000)
            savePosition();
    });
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
        if (status == QMediaPlayer::LoadingMedia)
            setBusy(tr("正在加载…"));
        else if (status == QMediaPlayer::StalledMedia)
            setBusy(tr("正在缓冲…"));
        else
            setBusy(QString());
        // 跳转进度后也会再报一次 LoadedMedia：打开后的处理(接着上次位置、自动播放)每个视频只做一次
        if ((status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) && !m_mediaOpened) {
            handleMediaOpened();
        }
        else if (status == QMediaPlayer::EndOfMedia) {
            // 播完了：记的位置清掉，下次从头开始
            if (!m_sourceKey.isEmpty() && m_positions.contains(m_sourceKey)) {
                m_positions.remove(m_sourceKey);
            }
            updatePlayButton();
            showControls();
        }
        else if (status == QMediaPlayer::InvalidMedia) {
            qWarning().noquote() << QStringLiteral("视频播放器：InvalidMedia（%1）%2")
                                        .arg(m_source.toString(), m_player->errorString());
            showToast(tr("播放失败（格式或播放源不受支持）"), true);
        }
    });
    connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error error, const QString &message) {
        qWarning().noquote() << QStringLiteral("视频播放器：播放错误 %1（%2）：%3")
                                    .arg(int(error))
                                    .arg(m_source.toString(), message);
        setBusy(QString());
        showToast(message.isEmpty() ? tr("播放失败") : tr("播放失败（%1）").arg(message), true);
    });
#else
    m_surface->placeholder = tr("此版本未包含 Qt Multimedia，无法播放视频");
#endif

    buildControls();
    buildPicker();
    applyPrefs();
    showPicker(true);
    if (m_files) {
        connect(m_files, &FileStore::listingChanged, this, &VideoTile::refreshFileList);
        connect(m_files, &FileStore::listingChanged, this, &VideoTile::updateFavoriteButton);
        connect(m_files, &FileStore::favoriteChanged, this, [this] {
            updateFavoriteButton();
            if (m_picker && !m_picker->isHidden())
                refreshFileList();  // 列表开着：收藏的排前面、星标跟着变(没开着的话打开时会重新列)
        });
    }
    refreshFileList();
}

VideoTile::~VideoTile()
{
    // 先断开帧的来源，后台线程还在转的那一帧转完发现 owner 没了，就不送了
    {
        QMutexLocker lock(&m_state->mutex);
        m_state->deliver = nullptr;
#ifdef VELIX_HAS_MULTIMEDIA
        m_state->guiConvert = nullptr;
        m_state->guiPending = QVideoFrame();
#endif
    }
#ifdef VELIX_HAS_MULTIMEDIA
    if (m_player) {
        m_player->stop();
        m_player->setVideoSink(nullptr);
    }
    {
        QMutexLocker lock(&m_state->mutex);
        m_state->converter = nullptr;  // 不再派新的转换；在转的那一帧由线程池析构时等它转完
    }
#endif
}

void VideoTile::buildControls()
{
    m_bar = new VideoControlBar(m_surface);
    m_barOpacity = new QGraphicsOpacityEffect(m_bar);
    m_barOpacity->setOpacity(0);
    m_bar->setGraphicsEffect(m_barOpacity);
    auto *layout = new QVBoxLayout(m_bar);
    layout->setContentsMargins(10, 18, 10, 6);
    layout->setSpacing(2);

    auto *seekRow = new QHBoxLayout;
    seekRow->setSpacing(8);
    m_timeLabel = new QLabel(QStringLiteral("0:00"), m_bar);
    m_durationLabel = new QLabel(QStringLiteral("0:00"), m_bar);
    for (QLabel *label : {m_timeLabel, m_durationLabel})
        label->setObjectName(QStringLiteral("videoTime"));
    m_seek = new SeekSlider(Qt::Horizontal, m_bar);
    m_seek->setObjectName(QStringLiteral("videoSeek"));
    m_seek->setRange(0, 1000);
    m_seek->setToolTip(tr("播放进度"));
    seekRow->addWidget(m_timeLabel);
    seekRow->addWidget(m_seek, 1);
    seekRow->addWidget(m_durationLabel);
    layout->addLayout(seekRow);

    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(2);
    m_buttonRow = buttons;
    auto makeButton = [this, buttons](const QString &icon, const QString &tip, auto slot) {
        auto *button = new QToolButton(m_bar);
        button->setObjectName(QStringLiteral("videoButton"));
        button->setToolTip(tip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        Theme::setButtonIcon(button, icon, QStringLiteral("videoControlText"), 16, QStringLiteral("accent"));
        connect(button, &QToolButton::clicked, this, slot);
        buttons->addWidget(button);
        return button;
    };
    auto makeStateButton = [this, buttons](const QString &tip, auto slot) {
        auto *button = new QToolButton(m_bar);
        button->setObjectName(QStringLiteral("videoButton"));
        button->setToolTip(tip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setIconSize(QSize(16, 16));
        connect(button, &QToolButton::clicked, this, slot);
        buttons->addWidget(button);
        return button;
    };
    m_playButton = makeStateButton( tr("播放 / 暂停（空格）"), [this] { togglePlay(); });
    // 上一帧 / 下一帧用键盘的 ← →
    QToolButton *prev = makeButton(QStringLiteral("video-prev"), tr("上一个视频（文件区同一文件夹）"), [this] { playAdjacent(-1); });
    QToolButton *next = makeButton(QStringLiteral("video-next"), tr("下一个视频（文件区同一文件夹）"), [this] { playAdjacent(1); });
    // 收藏当前视频(跟文件区的星标是同一个)：图标随收藏状态变，见 updateFavoriteButton
    m_favoriteButton = makeStateButton(tr("收藏"), [this] {
        const int index = m_files && sourceIsFileEntry() ? m_files->indexOf(m_lastFileId) : -1;
        if (index >= 0)
            m_files->setFavorite(m_lastFileId, !m_files->at(index).favorite);
    });

    m_rate = new QComboBox(m_bar);
    m_rate->setObjectName(QStringLiteral("videoRate"));
    m_rate->setFocusPolicy(Qt::NoFocus);
    m_rate->setToolTip(tr("播放倍速"));
    m_rate->setFixedWidth(m_rate->fontMetrics().horizontalAdvance(QStringLiteral("0.25×")) + 36);
    for (const double rate : {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0})
        m_rate->addItem(QStringLiteral("%1×").arg(rate), rate);
    connect(m_rate, &QComboBox::activated, this, [this] {
        m_playbackRate = m_rate->currentData().toDouble();
#ifdef VELIX_HAS_MULTIMEDIA
        m_player->setPlaybackRate(m_playbackRate);
#endif
    });
    buttons->addWidget(m_rate);

    m_loopButton = makeButton(QStringLiteral("video-loop"), tr("循环播放"), [this] {
        m_loop = !m_loop;
        applyPrefs();
    });
    buttons->addStretch(1);
    makeButton(QStringLiteral("video-folder"), tr("更换视频"), [this] { showPicker(true); });
    m_mirrorButton = makeButton(QStringLiteral("video-mirror"), tr("水平镜像"), [this] {
        m_mirror = !m_mirror;
        applyPrefs();
    });
    m_fitButton = makeButton(QStringLiteral("video-fit"), tr("适应 / 铺满"), [this] {
        m_cover = !m_cover;
        applyPrefs();
    });
    m_ratioButton = makeButton(QStringLiteral("video-ratio"), tr("锁定视频比例"), [this] {
        m_lockRatio = !m_lockRatio;
        applyPrefs();
        if (m_lockRatio)
            requestRatio();
    });
    QToolButton *snapshot = makeButton(QStringLiteral("video-camera"), tr("截图（将当前帧保存为 PNG）"), [this] { takeSnapshot(); });
    m_subtitleButton = makeButton("video-subtitles", tr("字幕"), [this] {
        auto *menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        fillSubtitleMenu(menu);
        menu->popup(m_subtitleButton->mapToGlobal(QPoint(0, -menu->sizeHint().height())));
    });
    m_subtitleButton->setAccessibleName(tr("字幕"));
    m_muteButton = makeStateButton(tr("静音"), [this] {
        m_muted = !m_muted;
        applyPrefs();
    });
    m_volume = new QSlider(Qt::Horizontal, m_bar);
    m_volume->setObjectName(QStringLiteral("videoVolume"));
    m_volume->setRange(0, 100);
    m_volume->setFixedWidth(64);
    m_volume->setFocusPolicy(Qt::NoFocus);
    m_volume->setToolTip(tr("音量"));
    connect(m_volume, &QSlider::valueChanged, this, [this](int value) {
        m_volumeLevel = value / 100.0;
        if (value > 0 && m_muted)
            m_muted = false;
        applyPrefs();
    });
    buttons->addWidget(m_volume);
    layout->addLayout(buttons);
    // 控件窄时放不下：先收起不常用的(排在前面的先收)
    m_collapsible = {m_volume, m_ratioButton, m_fitButton, m_mirrorButton, snapshot, m_rate, m_loopButton,
                     m_favoriteButton, prev, next, m_subtitleButton};
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &VideoTile::updateFavoriteButton);
    updateFavoriteButton();

    connect(m_seek, &QSlider::sliderPressed, this, [this] { m_seeking = true; });
    connect(m_seek, &QSlider::sliderMoved, this, [this](int value) {
#ifdef VELIX_HAS_MULTIMEDIA
        const qint64 target = m_player->duration() * value / 1000;
        m_timeLabel->setText(formatTime(target));
        // 拖动时画面跟着走：最多每 80 毫秒跳一次，免得解码器忙不过来
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_player->duration() > 0 && now - m_lastScrub >= 80) {
            m_lastScrub = now;
            m_player->setPosition(target);
        }
#else
        Q_UNUSED(value);
#endif
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] {
        m_seeking = false;
#ifdef VELIX_HAS_MULTIMEDIA
        if (m_player->duration() > 0) {
            m_seekTargetMs = m_player->duration() * m_seek->value() / 1000;
            m_seekHoldUntil = QDateTime::currentMSecsSinceEpoch() + 1500;
            m_player->setPosition(m_seekTargetMs);
            savePosition();
        }
#endif
        scheduleHideControls();
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &VideoTile::refreshStateIcons);
    m_bar->hide();
}

void VideoTile::buildPicker()
{
    // 跟原来网页版一样：整块毛玻璃上一排图标按钮和地址栏，下面是文件区里的视频。用途写在悬停提示里
    auto *picker = new VideoPicker(m_surface);
    m_picker = picker;
    auto *outer = new QVBoxLayout(m_picker);
    outer->setContentsMargins(26, 26, 26, 26);
    outer->addStretch(1);
    auto *column = new QWidget(m_picker);
    column->setMaximumWidth(480);
    auto *layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    auto *openButton = new QPushButton(column);
    openButton->setObjectName(QStringLiteral("videoPickerButton"));
    openButton->setProperty("role", "primary");
    openButton->setToolTip(tr("选择本机视频（也可直接拖入）"));
    Theme::setButtonIcon(openButton, QStringLiteral("video-folder"), QStringLiteral("onAccent"), 15);
    connect(openButton, &QPushButton::clicked, this, &VideoTile::openLocalFile);
    row->addWidget(openButton);

    m_urlInput = new QLineEdit(column);
    m_urlInput->setObjectName(QStringLiteral("videoUrlInput"));
    m_urlInput->setPlaceholderText(tr("视频地址"));
    m_urlInput->setFixedHeight(28);  // 跟两边的图标按钮一样高
    m_urlInput->setToolTip(tr("在线视频地址（http / https、rtsp），按回车播放"));
    connect(m_urlInput, &QLineEdit::returnPressed, this, &VideoTile::playUrlFromInput);
    // 输入了地址才出现的播放箭头
    QAction *go = m_urlInput->addAction(Theme::icon(QStringLiteral("video-go"), QStringLiteral("accent"), 15),
                                        QLineEdit::TrailingPosition);
    go->setToolTip(tr("播放"));
    go->setVisible(false);
    connect(go, &QAction::triggered, this, &VideoTile::playUrlFromInput);
    connect(m_urlInput, &QLineEdit::textChanged, go, [go](const QString &text) { go->setVisible(!text.trimmed().isEmpty()); });
    row->addWidget(m_urlInput, 1);

    m_backButton = new QPushButton(column);
    m_backButton->setObjectName(QStringLiteral("videoPickerButton"));
    m_backButton->setToolTip(tr("返回画面"));
    Theme::setButtonIcon(m_backButton, QStringLiteral("video-back"), QStringLiteral("iconText"), 15);
    connect(m_backButton, &QPushButton::clicked, this, [this] { showPicker(false); });
    row->addWidget(m_backButton);
    layout->addLayout(row);

    m_fileList = new QListWidget(column);
    m_fileList->setObjectName(QStringLiteral("videoFileList"));
    m_fileList->setToolTip(tr("文件区中的视频，单击播放"));
    m_fileList->setItemDelegate(new VideoFileDelegate(m_fileList));
    m_fileList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_fileList->setMouseTracking(true);
    m_fileList->viewport()->setAttribute(Qt::WA_Hover);
    m_fileList->setFrameShape(QFrame::NoFrame);
    connect(m_fileList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        playFileEntry(item->data(Qt::UserRole).toString());
    });
    layout->addWidget(m_fileList);

    outer->addWidget(column, 0, Qt::AlignHCenter);
    outer->addStretch(1);
    picker->content = column;
    column->installEventFilter(this);  // 按钮那一栏挪了 / 变了大小：毛玻璃跟着重算
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &VideoTile::updatePickerGlass);
}

void VideoTile::refreshFileList()
{
    if (!m_fileList)
        return;
    m_fileList->clear();
    QListWidgetItem *current = nullptr;
    if (m_files) {
        // 收藏的排在前面，其余按文件区的顺序
        QList<const FileEntry *> videos;
        for (int i = 0; i < m_files->count(); ++i) {
            const FileEntry &entry = m_files->at(i);
            if (isVideoFileName(entry.fileName()) || isVideoFileName(entry.name))
                videos.append(&entry);
        }
        std::stable_partition(videos.begin(), videos.end(), [](const FileEntry *entry) { return entry->favorite; });
        for (const FileEntry *video : std::as_const(videos)) {
            const FileEntry &entry = *video;
            const bool local = QFileInfo::exists(entry.path);
            QString meta;
            if (local)
                meta = QLocale().formattedDataSize(QFileInfo(entry.path).size(), 1, QLocale::DataSizeTraditionalFormat);
            else if (!entry.remote.isEmpty())
                meta = tr("在线");
            else
                meta = tr("缺失");
            auto *item = new QListWidgetItem(entry.name.isEmpty() ? entry.fileName() : entry.name, m_fileList);
            item->setData(Qt::UserRole, entry.id);
            item->setData(Qt::UserRole + 1, meta);
            item->setData(VideoFileDelegate::kFavoriteRole, entry.favorite);
            if (hasSource() && m_sourceKey == QStringLiteral("file:") + entry.id) {
                item->setData(VideoFileDelegate::kPlayingRole, true);
                current = item;
            }
            if (!local && entry.remote.isEmpty())
                item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
        }
    }
    if (!m_restoreFileId.isEmpty() && !hasSource() && playFileEntry(m_restoreFileId, false))
        m_restoreFileId.clear();
    // 文件区里没有视频就不显示列表；最多显示 5 行，多了滚动
    const int rows = m_fileList->count();
    m_fileList->setVisible(rows > 0);
    if (rows > 0)
        m_fileList->setFixedHeight(qMin(rows, 5) * m_fileList->sizeHintForRow(0));
    if (current)
        m_fileList->scrollToItem(current, QAbstractItemView::PositionAtCenter);  // 正在播放的滚到看得见
    layoutOverlays();
}

void VideoTile::applyPrefs()
{
    {
        QMutexLocker lock(&m_state->mutex);
        m_state->cover = m_cover;
        m_state->mirror = m_mirror;
#ifdef VELIX_HAS_MULTIMEDIA
        // 暂停时参数变了：拿最后一帧重新转
        reconvertLastFrame(m_state);
#endif
    }
    auto setChecked = [](QToolButton *button, bool on) {
        button->setProperty("active", on);
        button->style()->unpolish(button);
        button->style()->polish(button);
    };
    setChecked(m_loopButton, m_loop);
    setChecked(m_mirrorButton, m_mirror);
    setChecked(m_fitButton, m_cover);
    setChecked(m_ratioButton, m_lockRatio);
    m_loopButton->setToolTip(m_loop ? tr("循环播放（已开启）") : tr("循环播放"));
    m_fitButton->setToolTip(m_cover ? tr("铺满（单击切换为适应）") : tr("适应（单击切换为铺满）"));
    m_ratioButton->setToolTip(m_lockRatio ? tr("已锁定视频比例（单击解除）") : tr("锁定视频比例"));
    m_muteButton->setToolTip(m_muted ? tr("取消静音") : tr("静音"));
    refreshStateIcons();
    {
        const QSignalBlocker block(m_volume);
        m_volume->setValue(qRound(m_volumeLevel * 100));
    }
    int rateIndex = m_rate->findData(m_playbackRate);
    if (rateIndex < 0) {
        m_playbackRate = 1.0;
        rateIndex = m_rate->findData(1.0);
    }
    m_rate->setCurrentIndex(rateIndex);
    setAspectLock(m_lockRatio && m_state->sourceSize.height() > 0
                      ? double(m_state->sourceSize.width()) / m_state->sourceSize.height() : 0.0);
#ifdef VELIX_HAS_MULTIMEDIA
    m_audio->setVolume(float(m_volumeLevel));
    m_audio->setMuted(m_muted);
    m_player->setLoops(m_loop ? QMediaPlayer::Infinite : 1);
    m_player->setPlaybackRate(m_playbackRate);
#endif
}

QJsonObject VideoTile::saveSettings() const
{
    QJsonObject prefs{
        {"volume", m_volumeLevel},
        {"muted", m_muted},
        {"loop", m_loop},
        {"playbackRate", m_playbackRate},
        {"cover", m_cover},
        {"mirror", m_mirror},
        {"lockRatio", m_lockRatio},
    };
    if (!m_lastUrl.isEmpty())
        prefs.insert("lastUrl", m_lastUrl);
    if (!m_lastFileId.isEmpty())
        prefs.insert("lastFileId", m_lastFileId);
    QJsonObject settings{{"prefs", prefs}};
    if (!m_positions.isEmpty())
        settings.insert("positions", m_positions);
    return settings;
}

void VideoTile::loadSettings(const QJsonObject &settings)
{
    if (settings.contains("prefs")) {
        const QJsonObject prefs = settings.value("prefs").toObject();
        m_volumeLevel = qBound(0.0, prefs.value("volume").toDouble(m_volumeLevel), 1.0);
        m_muted = prefs.value("muted").toBool(m_muted);
        m_loop = prefs.value("loop").toBool(m_loop);
        m_playbackRate = prefs.value("playbackRate").toDouble(m_playbackRate);
        m_cover = prefs.value("cover").toBool(m_cover);
        m_mirror = prefs.value("mirror").toBool(m_mirror);
        m_lockRatio = prefs.value("lockRatio").toBool(m_lockRatio);
        m_lastUrl = prefs.value("lastUrl").toString(m_lastUrl);
        m_lastFileId = prefs.value("lastFileId").toString(m_lastFileId);
        if (m_urlInput && !m_lastUrl.isEmpty())
            m_urlInput->setText(m_lastUrl);
        applyPrefs();
    }
    if (settings.contains("positions"))
        m_positions = settings.value("positions").toObject();

    if (settings.value("subtitle").isObject()) {
        const QJsonObject sub = settings.value("subtitle").toObject();
        if (sub.contains("path")) {
            const QString subPath = sub.value("path").toString().trimmed();
            if (subPath.isEmpty())
                selectSubtitle(-1);
            else
                loadSubtitle(subPath);
        } else if (sub.contains("track")) {
            selectSubtitle(sub.value("track").toInt(-1));
        }
        if (sub.value("resetOffset").toBool(false)) {
            resetSubtitleTiming();
        } else if (sub.contains("offsetMs")) {
            m_subtitleOffsetMs = qBound(qint64(-600000), sub.value("offsetMs").toInteger(0), qint64(600000));
            updateSubtitle();
        }
    }

    if (settings.value("play").isObject()) {
        handlePlayRequest(settings.value("play").toObject());
    }
    else if (!m_restoredFromSettings && !hasSource() && !m_lastFileId.isEmpty() && m_files) {
        // 打开布局：接着放上次的文件区视频(停在上次的位置，不自动播放；文件不在了就不提示)。
        // 打开布局时文件区比控件晚读进来：现在找不到就等文件区变了再找一次
        if (!playFileEntry(m_lastFileId, false))
            m_restoreFileId = m_lastFileId;
    }
    m_restoredFromSettings = true;
}

// 软件(AI 助手等)要求播放：play = {file: 文件区的编号或名字} 或 {url: 在线地址}，可带 time(从第几秒开始)。
// 不存进设置，同样的请求再来一次也会再播
void VideoTile::handlePlayRequest(const QJsonObject &request)
{
    const double time = request.value("time").toDouble(-1);
    m_pendingSeekMs = time > 0 ? qint64(time * 1000) : -1;
    const QString url = request.value("url").toString().trimmed();
    if (!url.isEmpty()) {
        m_urlInput->setText(url);
        playUrlFromInput();
        return;
    }
    const QString key = request.value("file").toString().trimmed();
    if (key.isEmpty())
        return;
    if (!m_files) {
        showToast(tr("文件区中没有找到「%1」").arg(key), true);
        return;
    }
    int found = -1;
    for (int i = 0; i < m_files->count() && found < 0; ++i)
        if (m_files->at(i).id == key)
            found = i;
    for (int i = 0; i < m_files->count() && found < 0; ++i) {
        const FileEntry &entry = m_files->at(i);
        if (entry.name.compare(key, Qt::CaseInsensitive) == 0 || entry.fileName().compare(key, Qt::CaseInsensitive) == 0)
            found = i;
    }
    for (int i = 0; i < m_files->count() && found < 0; ++i)
        if (m_files->at(i).name.contains(key, Qt::CaseInsensitive))
            found = i;
    if (found >= 0)
        playFileEntry(m_files->at(found).id);
    else
        showToast(tr("文件区中没有找到「%1」").arg(key), true);
}

bool VideoTile::playFileEntry(const QString &id, bool autoplay)
{
    for (int i = 0; m_files && i < m_files->count(); ++i) {
        const FileEntry &entry = m_files->at(i);
        if (entry.id != id)
            continue;
        const QString label = entry.name.isEmpty() ? entry.fileName() : entry.name;
        QUrl url;
        if (QFileInfo::exists(entry.path))
            url = QUrl::fromLocalFile(entry.path);
        else if (!entry.remote.isEmpty())
            url = QUrl(LocalMediaServer::instance()->urlForRemote(entry.remote));  // 没下载的在线文件：在线播放
        if (url.isEmpty()) {
            if (autoplay)
                showToast(tr("文件「%1」不存在，可在文件区「…」→「查看失效文件」中找回").arg(label), true);
            return false;
        }
        m_lastFileId = entry.id;
        loadSource(url, QStringLiteral("file:") + entry.id, label, autoplay);
        return true;
    }
    return false;
}

void VideoTile::openLocalFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("打开视频"), QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),
        tr("视频文件 (*.mp4 *.m4v *.mov *.webm *.mkv *.avi *.ogv *.ts *.flv *.wmv);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    m_lastFileId.clear();
    loadSource(QUrl::fromLocalFile(path), QStringLiteral("src:") + QFileInfo(path).fileName(), QFileInfo(path).fileName(), true);
}

void VideoTile::playUrlFromInput()
{
    const QString text = m_urlInput->text().trimmed();
    const QUrl url = QUrl::fromUserInput(text);
    const QString scheme = url.scheme().toLower();
    if (text.isEmpty() || !url.isValid()
        || !(scheme == QLatin1String("http") || scheme == QLatin1String("https") || scheme == QLatin1String("rtsp"))) {
        showToast(tr("请输入以 http://、https:// 或 rtsp:// 开头的视频地址"), true);
        return;
    }
    m_lastUrl = text;
    m_lastFileId.clear();
    const QString name = QFileInfo(url.path()).fileName();
    loadSource(url, QStringLiteral("src:") + text, name.isEmpty() ? url.host() : name, true);
}

void VideoTile::loadSource(const QUrl &url, const QString &key, const QString &label, bool autoplay)
{
    m_restoreFileId.clear();
    savePosition();  // 换之前记下旧视频的位置
    resetSubtitleTiming();
    m_externalSubtitles = {};
    selectSubtitle(-1);
    m_source = url;
    m_sourceKey = key;
    m_sourceLabel = label;
    m_autoplay = autoplay;
    updateFavoriteButton();
    if (m_picker && !m_picker->isHidden())
        refreshFileList();  // 列表开着：标记跟着换
    m_ratioSize = QSize();
    m_mediaOpened = false;
    m_guiNullFrameLogged = false;
    {
        QMutexLocker lock(&m_state->mutex);
        m_state->image = QImage();
        m_state->sourceSize = QSize();
        m_state->pendingImage = QImage();
        m_state->lastImage = QImage();
        if (m_state->target.isEmpty() && !m_surface->size().isEmpty()) {
            const qreal dpr = m_surface->devicePixelRatioF();
            m_state->target = m_surface->size() * dpr;
            m_state->dpr = dpr;
        }
#ifdef VELIX_HAS_MULTIMEDIA
        m_state->pending = QVideoFrame();
        m_state->last = QVideoFrame();
        m_state->guiPending = QVideoFrame();
#endif
    }
    m_surface->image = QImage();
    m_surface->update();
    setTitle(label.isEmpty() ? tr("未命名视频") : label);
    showPicker(false);
    showControls();
#ifdef VELIX_HAS_MULTIMEDIA
    if (!m_player->isAvailable()) {
        qWarning().noquote() << QStringLiteral("视频播放器：QMediaPlayer 不可用，无法播放 %1").arg(url.toString());
        showToast(tr("播放失败（未找到视频解码后端，请检查 Qt Multimedia / FFmpeg 插件）"), true);
        return;
    }
    m_player->stop();
    // 同一个地址重新打开时，QMediaPlayer::setSource 会因为地址没变而忽略，先清空再设
    if (m_player->source() == url)
        m_player->setSource(QUrl());
    m_player->setSource(url);
    if (url.isLocalFile()) {
        const QFileInfo video(url.toLocalFile());
        for (const auto &suffix : {QStringLiteral(".srt"), QStringLiteral(".vtt")}) {
            const QString path = video.dir().filePath(video.completeBaseName() + suffix);
            if (m_externalSubtitles.load(path)) {
                selectSubtitle(-2);
                break;
            }
        }
    }
    const auto status = m_player->mediaStatus();
    if (!m_mediaOpened && (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia))
        handleMediaOpened();
    else if (m_autoplay)
        m_player->play();
#else
    showToast(tr("此版本未包含 Qt Multimedia，无法播放视频"), true);
#endif
}

void VideoTile::handleMediaOpened()
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (m_mediaOpened)
        return;
    m_mediaOpened = true;
    const qint64 duration = m_player->duration();
    qint64 seekTo = -1;
    if (m_pendingSeekMs > 0 && (duration <= 0 || m_pendingSeekMs < duration))
        seekTo = m_pendingSeekMs;
    else if (!m_sourceKey.isEmpty()) {
        const double saved = m_positions.value(m_sourceKey).toObject().value("t").toDouble();
        if (saved > 3 && duration > 0 && saved * 1000 < duration - 3000) {
            seekTo = qint64(saved * 1000);
            showToast(tr("已从 %1 继续播放").arg(formatTime(seekTo)));
        }
    }
    m_pendingSeekMs = -1;
    if (seekTo > 0)
        m_player->setPosition(seekTo);
    if (m_autoplay)
        m_player->play();
    else
        m_player->pause();  // 停在第一帧，看得到画面
#endif
}

void VideoTile::convertFrameOnGuiThread(const QVideoFrame &frame)
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!frame.isValid())
        return;
    const QImage full = frame.toImage();
    if (full.isNull()) {
        if (!m_guiNullFrameLogged) {
            m_guiNullFrameLogged = true;
            qWarning().noquote()
                << QStringLiteral("视频播放器：主线程转换画面也失败（pixelFormat=%1, handleType=%2, size=%3x%4）")
                       .arg(int(frame.pixelFormat()))
                       .arg(int(frame.handleType()))
                       .arg(frame.width())
                       .arg(frame.height());
            showToast(tr("视频画面解码失败（当前显卡或格式不受支持）"), true);
        }
        return;
    }
    QMutexLocker lock(&m_state->mutex);
    m_state->pendingImage = full;
    m_state->lastImage = full;
    kick(m_state);
#else
    Q_UNUSED(frame);
#endif
}

QImage VideoTile::currentFrame() const
{
    return m_surface->image;
}

void VideoTile::frameReady()
{
    QSize source;
    {
        QMutexLocker lock(&m_state->mutex);
        m_surface->image = m_state->image;
        m_surface->topGlass = m_state->topGlass;
        m_surface->bottomGlass = m_state->bottomGlass;
        source = m_state->sourceSize;
        static_cast<VideoPicker *>(m_picker)->setLayer(m_state->pickerLayer, m_state->pickerOffset);
    }
    m_surface->update();
    // 画面大小变了就按新的比例调一次。不能只调一次：换视频时上一个视频的最后一帧可能还在后台转换，
    // 换完才送到，按它调了比例，新视频的画面来了就不会再调(有时自适应、有时不会)
    if (source.isValid() && source != m_ratioSize) {
        m_ratioSize = source;
        requestRatio();
    }
}

void VideoTile::requestRatio()
{
    QSize source;
    {
        QMutexLocker lock(&m_state->mutex);
        source = m_state->sourceSize;
    }
    if (!source.isValid() || source.height() <= 0)
        return;
    const double ratio = double(source.width()) / source.height();
    if (!m_lockRatio)
        return;
    setAspectLock(ratio);
    // 工作台还没显示时列宽不是最终的，按那时的大小调出来的比例不对：显示出来稍等一下再调
    if (!isVisible()) {
        m_ratioOnShow = true;
        return;
    }
    emit aspectRatioRequested(ratio);
}

void VideoTile::togglePlay()
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!hasSource()) {
        openLocalFile();
        return;
    }
    if (m_player->playbackState() == QMediaPlayer::PlayingState)
        m_player->pause();
    else
        m_player->play();
#endif
}

void VideoTile::seekBy(qint64 ms)
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!hasSource())
        return;
    qint64 target = qMax<qint64>(0, m_player->position() + ms);
    if (m_player->duration() > 0)
        target = qMin(target, m_player->duration());
    m_player->setPosition(target);
    savePosition();
#else
    Q_UNUSED(ms);
#endif
}

bool VideoTile::sourceIsFileEntry() const
{
    return hasSource() && !m_lastFileId.isEmpty() && m_sourceKey == QStringLiteral("file:") + m_lastFileId;
}

void VideoTile::updateFavoriteButton()
{
    if (!m_favoriteButton)
        return;
    const int index = m_files && sourceIsFileEntry() ? m_files->indexOf(m_lastFileId) : -1;
    const bool favorite = index >= 0 && m_files->at(index).favorite;
    m_favoriteButton->setEnabled(index >= 0);
    m_favoriteButton->setIcon(Theme::icon(favorite ? QStringLiteral("star-filled") : QStringLiteral("star"),
                                          favorite ? QStringLiteral("warning") : QStringLiteral("videoControlText"),
                                          16, QStringLiteral("warning")));
    m_favoriteButton->setToolTip(index < 0 ? tr("只有文件区中的视频可以收藏")
                                           : favorite ? tr("取消收藏") : tr("收藏"));
}

QString VideoTile::adjacentVideo(int direction) const
{
    if (!m_files || !sourceIsFileEntry())
        return {};
    const FileEntry *current = nullptr;
    for (int i = 0; i < m_files->count() && !current; ++i)
        if (m_files->at(i).id == m_lastFileId)
            current = &m_files->at(i);
    if (!current)
        return {};
    // 同一文件夹里能播放的视频，按文件名排(数字按大小：第2集在第10集前面)
    QList<const FileEntry *> videos;
    for (int i = 0; i < m_files->count(); ++i) {
        const FileEntry &entry = m_files->at(i);
        if (entry.folder != current->folder
            || (!isVideoFileName(entry.fileName()) && !isVideoFileName(entry.name)))
            continue;
        if (&entry == current || QFileInfo::exists(entry.path) || !entry.remote.isEmpty())
            videos.append(&entry);
    }
    std::stable_sort(videos.begin(), videos.end(), [](const FileEntry *a, const FileEntry *b) {
        return FileStore::naturalCompare(a->fileName(), b->fileName()) < 0;
    });
    const qsizetype index = videos.indexOf(current) + direction;
    return index >= 0 && index < videos.size() ? videos.at(index)->id : QString();
}

void VideoTile::playAdjacent(int direction)
{
    const QString id = adjacentVideo(direction);
    if (!id.isEmpty())
        playFileEntry(id, true);
    else if (!sourceIsFileEntry())
        showToast(tr("当前视频不在文件区中，无法切换上一个 / 下一个"));
    else
        showToast(direction < 0 ? tr("已是文件夹中的第一个视频") : tr("已是文件夹中的最后一个视频"));
}

void VideoTile::stepFrame(int direction)
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (!hasSource())
        return;
    if (m_player->playbackState() == QMediaPlayer::PlayingState)
        m_player->pause();
    seekBy(direction * kFrameStepMs);
#else
    Q_UNUSED(direction);
#endif
}

void VideoTile::takeSnapshot()
{
#ifdef VELIX_HAS_MULTIMEDIA
    QVideoFrame frame;
    QImage cached;
    {
        QMutexLocker lock(&m_state->mutex);
        frame = m_state->last;
        cached = m_state->lastImage;
    }
    QImage image = frame.toImage();
    if (image.isNull())
        image = cached;
    if (image.isNull()) {
        showToast(tr("当前没有可截取的画面"), true);
        return;
    }
    if (m_mirror)
        image = image.flipped(Qt::Horizontal);
    const QString base = QFileInfo(m_sourceLabel).completeBaseName();
    const QString suggested = QStringLiteral("%1_%2.png")
                                  .arg(base.isEmpty() ? QStringLiteral("video") : base,
                                       formatTime(m_player->position()).replace(QLatin1Char(':'), QLatin1Char('-')));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("保存截图"), QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).filePath(suggested),
        tr("PNG 图片 (*.png)"));
    if (path.isEmpty())
        return;
    if (image.save(path, "PNG"))
        showToast(tr("截图已保存"));
    else
        showToast(tr("截图保存失败"), true);
#endif
}

void VideoTile::showPicker(bool show)
{
    if (show)
        refreshFileList();  // 标出正在播放的那个
    m_picker->setVisible(show);
    updatePickerGlass();
    m_backButton->setVisible(hasSource());
    if (show)
        m_picker->raise();
    else if (hasSource())
        showControls();
    chromeOpacityChanged(chromeOpacity());  // 选视频时没有控制栏
    layoutOverlays();
}

bool VideoTile::isBusy() const
{
    return !m_pendingBusyText.isEmpty();
}

void VideoTile::setBusy(const QString &text)
{
    if (text == m_pendingBusyText)
        return;
    m_pendingBusyText = text;
    if (text.isEmpty()) {
        m_busyDelay->stop();
        m_busySpin->stop();
        if (!m_surface->busyText.isEmpty()) {
            m_surface->busyText.clear();
            m_surface->update();
        }
    }
    else if (!m_surface->busyText.isEmpty()) {
        m_surface->busyText = text;  // 已经在转：只换字
        m_surface->update();
    }
    else
        m_busyDelay->start();
}

void VideoTile::showToast(const QString &text, bool error)
{
    m_toast->setText(text);
    m_toast->setProperty("error", error);
    m_toast->style()->unpolish(m_toast);
    m_toast->style()->polish(m_toast);
    m_toast->show();
    m_toast->raise();
    layoutOverlays();
    m_toastTimer->start(error ? 4500 : 2600);
}

void VideoTile::showControls()
{
    setChromeIdle(false);
    scheduleHideControls();
}

// 控制栏和上下的毛玻璃跟名称、✕ 用同一个淡入淡出(基类管鼠标进出)。
// 还没选视频、正在选视频时没有控制栏。毛玻璃只在显示期间由后台线程计算
void VideoTile::chromeOpacityChanged(double opacity)
{
    if (!m_bar || !m_picker)
        return;  // 还在构造
    const double bar = hasSource() && !m_picker->isVisible() ? opacity : 0.0;
    if (bar > 0.0 && !m_bar->isVisible()) {
        m_bar->show();
        m_bar->raise();
        layoutOverlays();
        setGlassActive(true);
    }
    m_surface->glassOpacity = bar;
    m_barOpacity->setOpacity(bar);
    m_barOpacity->setEnabled(bar < 1.0);  // 完全显示时不走离屏绘制
    if (bar <= 0.0 && m_bar->isVisible()) {
        m_bar->hide();
        layoutSubtitle();
        setGlassActive(false);
    }
    m_surface->update();
}

void VideoTile::setGlassActive(bool active)
{
    QMutexLocker lock(&m_state->mutex);
    if (m_state->glass == active)
        return;
    m_state->glass = active;
    if (!active) {
        m_state->topGlass = QImage();
        m_state->bottomGlass = QImage();
        m_surface->topGlass = QImage();
        m_surface->bottomGlass = QImage();
        return;
    }
#ifdef VELIX_HAS_MULTIMEDIA
    // 暂停时也要有毛玻璃：拿最后一帧重新算
    reconvertLastFrame(m_state);
#endif
}

// 选视频的遮罩显示着：告诉后台线程按钮那一栏在哪、底色，拿最后一帧马上算一次(暂停时也有毛玻璃)
void VideoTile::updatePickerGlass()
{
    if (!m_picker)
        return;
    auto *picker = static_cast<VideoPicker *>(m_picker);
    const bool active = !m_picker->isHidden() && hasSource();
    QMutexLocker lock(&m_state->mutex);
    m_state->picker = active;
    if (!active) {
        m_state->pickerLayer = QImage();
        picker->setLayer({}, {});
        return;
    }
    m_state->pickerSize = m_picker->size();
    m_state->pickerAround = picker->content ? picker->content->geometry() : m_picker->rect();
    m_state->pickerTint = Theme::color(QStringLiteral("tileBg"));
#ifdef VELIX_HAS_MULTIMEDIA
    reconvertLastFrame(m_state);
#endif
}

void VideoTile::scheduleHideControls()
{
    m_hideTimer->start();
}

void VideoTile::savePosition()
{
#ifdef VELIX_HAS_MULTIMEDIA
    if (m_sourceKey.isEmpty() || !m_player || m_player->duration() <= 0)
        return;
    m_lastPositionSave = QDateTime::currentMSecsSinceEpoch();
    const double seconds = (m_seekHoldUntil > 0 ? m_seekTargetMs : m_player->position()) / 1000.0;
    const double duration = m_player->duration() / 1000.0;
    if (seconds <= 3 || seconds >= duration - 3) {
        m_positions.remove(m_sourceKey);
        return;
    }
    m_positions.insert(m_sourceKey, QJsonObject{{"t", seconds}, {"at", double(m_lastPositionSave)}});
    // 只留最近的 50 个
    while (m_positions.size() > kPositionLimit) {
        QString oldest;
        double oldestAt = 0;
        for (auto it = m_positions.begin(); it != m_positions.end(); ++it) {
            const double at = it.value().toObject().value("at").toDouble();
            if (oldest.isEmpty() || at < oldestAt) {
                oldest = it.key();
                oldestAt = at;
            }
        }
        m_positions.remove(oldest);
    }
#endif
}

void VideoTile::updatePlayButton()
{
#ifdef VELIX_HAS_MULTIMEDIA
    const bool playing = m_player->playbackState() == QMediaPlayer::PlayingState;
    refreshStateIcons();
    m_playButton->setToolTip(playing ? tr("暂停（空格）") : tr("播放（空格）"));
#endif
}

// 播放 / 暂停、音量 / 静音的图标随状态变：直接换图标(setButtonIcon 每次都会再连一次主题信号)
void VideoTile::refreshStateIcons()
{
    bool playing = false;
#ifdef VELIX_HAS_MULTIMEDIA
    playing = m_player->playbackState() == QMediaPlayer::PlayingState;
#endif
    const QString text = QStringLiteral("videoControlText"), hover = QStringLiteral("accent");
    m_playButton->setIcon(Theme::icon(playing ? QStringLiteral("video-pause") : QStringLiteral("video-play"), text, 16, hover));
    m_muteButton->setIcon(Theme::icon(m_muted || m_volumeLevel <= 0 ? QStringLiteral("video-muted") : QStringLiteral("video-volume"),
                                      text, 16, hover));
}

void VideoTile::updateTimeLabels()
{
#ifdef VELIX_HAS_MULTIMEDIA
    const qint64 duration = m_player->duration();
    m_durationLabel->setText(formatTime(duration));
    if (m_seeking)
        return;
    // 刚松开进度条：播放器还会报几次跳之前的位置，这段时间进度条停在松手的地方，不往回跳
    if (m_seekHoldUntil > 0) {
        if (QDateTime::currentMSecsSinceEpoch() < m_seekHoldUntil && qAbs(m_player->position() - m_seekTargetMs) > 400)
            return;
        m_seekHoldUntil = 0;
    }
    m_timeLabel->setText(formatTime(m_player->position()));
    const QSignalBlocker block(m_seek);
    m_seek->setValue(duration > 0 ? int(m_player->position() * 1000 / duration) : 0);
#endif
}

void VideoTile::layoutOverlays()
{
    const QRect area = m_surface->rect();
    if (m_bar) {
        // 这一排要多宽：自己按各部件的 sizeHint 加(隐藏子部件时布局的最小尺寸不一定马上更新)
        auto rowWidth = [this] {
            const QMargins margins = m_bar->layout()->contentsMargins();
            int width = margins.left() + margins.right();
            for (int i = 0; i < m_buttonRow->count(); ++i) {
                QWidget *widget = m_buttonRow->itemAt(i)->widget();
                if (widget && !widget->isHidden())
                    width += widget->sizeHint().width() + m_buttonRow->spacing();
            }
            return width;
        };
        for (QWidget *widget : std::as_const(m_collapsible))
            widget->setVisible(true);
        for (QWidget *widget : std::as_const(m_collapsible)) {
            if (rowWidth() <= area.width())
                break;
            widget->setVisible(false);
        }
        const int height = m_bar->sizeHint().height();
        // 底部毛玻璃比控制栏高一截，往上渐渐消失
        m_surface->glassBottom = height + 34;
        const qreal dpr = m_surface->devicePixelRatioF();
        {
            QMutexLocker lock(&m_state->mutex);
            m_state->glassTop = qRound(m_surface->glassTop * dpr);
            m_state->glassBottom = qRound(m_surface->glassBottom * dpr);
        }
        m_bar->setGeometry(0, area.height() - height, area.width(), height);
    }
    if (m_picker) {
        m_picker->setGeometry(area);
        if (m_fileList && m_fileList->parentWidget())
            m_fileList->parentWidget()->setFixedWidth(qMin(480, qMax(0, area.width() - 52)));
        if (!m_picker->isHidden())
            updatePickerGlass();
    }
    layoutSubtitle();
    if (m_toast && m_toast->isVisible()) {
        const int width = qMin(area.width() - 24, m_toast->fontMetrics().horizontalAdvance(m_toast->text()) + 32);
        const int height = m_toast->heightForWidth(width) > 0 ? m_toast->heightForWidth(width) + 12 : 30;
        m_toast->setGeometry((area.width() - width) / 2, 12, qMax(width, 0), height);
    }
}

void VideoTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    layoutOverlays();
}

// 关掉的控件先藏起来留着(可以撤销)，过一会儿才删：藏起来就暂停，不然还听得到声音。
// 切换页面、收起工作台是外面藏起来，控件自己没藏(isHidden 为 false)，照常播放
void VideoTile::hideEvent(QHideEvent *event)
{
    Tile::hideEvent(event);
#ifdef VELIX_HAS_MULTIMEDIA
    if (isHidden() && !isRelocating() && m_player && m_player->playbackState() == QMediaPlayer::PlayingState)
        m_player->pause();
#endif
}

void VideoTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    if (m_ratioOnShow) {
        m_ratioOnShow = false;
        QTimer::singleShot(300, this, [this] { requestRatio(); });
    }
}

void VideoTile::enterEvent(QEnterEvent *event)
{
    Tile::enterEvent(event);
    showControls();
}

bool VideoTile::eventFilter(QObject *watched, QEvent *event)
{
    if (m_picker && watched == static_cast<VideoPicker *>(m_picker)->content
        && (event->type() == QEvent::Move || event->type() == QEvent::Resize))
        updatePickerGlass();
    if (watched == m_surface) {
        switch (event->type()) {
        case QEvent::Resize: {
            const qreal dpr = m_surface->devicePixelRatioF();
            QMutexLocker lock(&m_state->mutex);
            m_state->target = m_surface->size() * dpr;
            m_state->dpr = dpr;
#ifdef VELIX_HAS_MULTIMEDIA
            reconvertLastFrame(m_state);
#endif
            lock.unlock();
            layoutOverlays();
            break;
        }
        case QEvent::MouseMove:
            showControls();
            break;
        case QEvent::MouseButtonRelease: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            // 只有直接点在画面上才算：控制栏空白处、卡片上点的会冒泡到这里，不算
            if (mouse->button() == Qt::LeftButton && hasSource() && !m_picker->isVisible()
                && !m_surface->childAt(mouse->position().toPoint()))
                togglePlay();
            break;
        }
        case QEvent::KeyPress: {
            auto *key = static_cast<QKeyEvent *>(event);
            switch (key->key()) {
            case Qt::Key_Space: togglePlay(); return true;
            // ← → 逐帧；按住 Shift 快退 / 快进 5 秒
            case Qt::Key_Left:
                key->modifiers() & Qt::ShiftModifier ? seekBy(-5000) : stepFrame(-1);
                return true;
            case Qt::Key_Right:
                key->modifiers() & Qt::ShiftModifier ? seekBy(5000) : stepFrame(1);
                return true;
            case Qt::Key_Comma: stepFrame(-1); return true;
            case Qt::Key_Period: stepFrame(1); return true;
            default: break;
            }
            break;
        }
        case QEvent::DragEnter: {
            auto *drag = static_cast<QDragEnterEvent *>(event);
            if (drag->mimeData()->hasUrls() && drag->mimeData()->urls().value(0).isLocalFile()) {
                drag->acceptProposedAction();
                return true;
            }
            break;
        }
        case QEvent::Drop: {
            auto *drop = static_cast<QDropEvent *>(event);
            const QUrl url = drop->mimeData()->urls().value(0);
            if (url.isLocalFile()) {
                drop->acceptProposedAction();
                const auto suffix = QFileInfo(url.toLocalFile()).suffix().toLower();
                if (suffix == "srt" || suffix == "vtt") {
                    loadSubtitle(url.toLocalFile());
                    return true;
                }
                m_lastFileId.clear();
                const QString name = QFileInfo(url.toLocalFile()).fileName();
                loadSource(url, QStringLiteral("src:") + name, name, true);
                return true;
            }
            break;
        }
        default:
            break;
        }
    }
    return Tile::eventFilter(watched, event);
}

void VideoTile::fillSubtitleMenu(QMenu *menu)
{
    auto *group = new QActionGroup(menu);
    const auto addTrack = [this, menu, group](const QString &name, int track) {
        QAction *action = menu->addAction(name, this, [this, track] { selectSubtitle(track); });
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(m_subtitleTrack == track);
        action->setData(track);
    };
    addTrack(tr("关闭字幕"), -1);
#ifdef VELIX_HAS_MULTIMEDIA
    const auto tracks = m_player->subtitleTracks();
    for (int i = 0; i < tracks.size(); ++i) {
        const auto &meta = tracks.at(i);
        QString title = meta.stringValue(QMediaMetaData::Title);
        if (title.isEmpty())
            title = meta.stringValue(QMediaMetaData::Language);
        QString name = tr("内嵌字幕 %1").arg(i + 1);
        if (!title.isEmpty())
            name += QStringLiteral(" · ") + title.replace("&", "&&");
        addTrack(name, i);
    }
#endif
    if (!m_externalSubtitles.fileName().isEmpty())
        addTrack(m_externalSubtitles.fileName().replace("&", "&&"), -2);
    menu->addSeparator();
    if (m_subtitleTrack == -2) {
        const QString offset = (m_subtitleOffsetMs > 0 ? QStringLiteral("+") : QString())
                               + QString::number(m_subtitleOffsetMs / 1000.0, 'f', 3);
        menu->addAction(tr("字幕时间 · %1 秒…").arg(offset), this, &VideoTile::editSubtitleTiming)
            ->setObjectName("videoSubtitleTiming");
        menu->addSeparator();
    }
    if (m_files)
        menu->addAction(tr("从文件区选择…"), this, &VideoTile::chooseSubtitleEntry);
    menu->addAction(tr("从本机选择…"), this, [this] {
        // 不在菜单的鼠标事件里运行原生文件对话框的嵌套事件循环。
        auto *dialog = new QFileDialog(this, tr("加载字幕文件"),
            m_source.isLocalFile() ? QFileInfo(m_source.toLocalFile()).absolutePath() : QString(),
            tr("字幕文件 (*.srt *.vtt)"));
        dialog->setObjectName("videoSubtitleDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setFileMode(QFileDialog::ExistingFile);
        connect(dialog, &QFileDialog::fileSelected, this, [this, source = m_source](const QString &path) {
            if (!path.isEmpty() && m_source == source)
                loadSubtitle(path);
        });
        dialog->open();
    });
}

void VideoTile::editSubtitleTiming()
{
    if (m_subtitleTrack != -2)
        return;
    if (m_timingDialog && m_timingDialog->isVisible()) {
        m_timingDialog->raise();
        m_timingDialog->activateWindow();
        return;
    }
    auto *dialog = new QDialog(this);
    dialog->setObjectName("videoTimingDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("外挂字幕时间"));
    auto *layout = new QVBoxLayout(dialog);
    layout->addWidget(new QLabel(tr("负数提前，正数延后。调整时可直接预览。"), dialog));
    auto *row = new QHBoxLayout;
    auto *earlier = new QPushButton(tr("提前 0.1 秒"), dialog);
    auto *later = new QPushButton(tr("延后 0.1 秒"), dialog);
    auto *seconds = new QDoubleSpinBox(dialog);
    seconds->setObjectName("subtitleOffsetSeconds");
    seconds->setDecimals(3);
    seconds->setRange(-3600, 3600);
    seconds->setSingleStep(0.1);
    seconds->setSuffix(tr(" 秒"));
    seconds->setValue(m_subtitleOffsetMs / 1000.0);
    for (auto *button : {earlier, later}) {
        button->setAutoRepeat(true);
        button->setAutoDefault(false);
    }
    connect(earlier, &QPushButton::clicked, seconds, &QDoubleSpinBox::stepDown);
    connect(later, &QPushButton::clicked, seconds, &QDoubleSpinBox::stepUp);
    row->addWidget(earlier);
    row->addWidget(seconds, 1);
    row->addWidget(later);
    layout->addLayout(row);
    auto *buttons = new QDialogButtonBox(dialog);
    auto *reset = buttons->addButton(tr("重置"), QDialogButtonBox::ResetRole);
    auto *done = buttons->addButton(tr("完成"), QDialogButtonBox::AcceptRole);
    done->setDefault(true);
    connect(reset, &QPushButton::clicked, seconds, [seconds] { seconds->setValue(0); });
    connect(done, &QPushButton::clicked, dialog, &QDialog::accept);
    layout->addWidget(buttons);
    connect(seconds, &QDoubleSpinBox::valueChanged, dialog, [this](double value) {
        m_subtitleOffsetMs = qRound64(value * 1000);
        updateSubtitle();
    });
    m_timingDialog = dialog;
    dialog->show(); // 调节期间仍可暂停、拖动进度条和回放
    seconds->setFocus();
    seconds->selectAll();
}

void VideoTile::resetSubtitleTiming()
{
    if (m_timingDialog)
        m_timingDialog->close();
    m_subtitleOffsetMs = 0;
}

void VideoTile::chooseSubtitleEntry()
{
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("从文件区选择字幕"));
    dialog->resize(460, 380);
    auto *layout = new QVBoxLayout(dialog);
    auto *search = new QLineEdit(dialog);
    search->setPlaceholderText(tr("搜索字幕名称或文件夹"));
    layout->addWidget(search);
    auto *list = new QListWidget(dialog);
    list->setObjectName("videoSubtitleFiles");
    layout->addWidget(list);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(list, &QListWidget::itemActivated, dialog, &QDialog::accept);

    // 只查文件区索引，不在列出候选项时访问在线目录。
    const int current = sourceIsFileEntry() ? m_files->indexOf(m_lastFileId) : -1;
    const auto isSubtitle = [](const QString &name) {
        return name.endsWith(".srt", Qt::CaseInsensitive) || name.endsWith(".vtt", Qt::CaseInsensitive);
    };
    int nearby = 0;
    for (int i = 0; i < m_files->count(); ++i) {
        const auto &entry = m_files->at(i);
        const QString file = entry.remote.isEmpty() ? entry.fileName() : entry.remote.section('/', -1);
        if (!isSubtitle(file) && !isSubtitle(entry.name))
            continue;
        QString title = entry.name.isEmpty() ? file : entry.name;
        if (!file.isEmpty() && title != file)
            title += QStringLiteral(" · ") + file;
        if (!entry.folder.isEmpty())
            title.prepend(entry.folder + "/");
        auto *item = new QListWidgetItem(title);
        item->setToolTip(title);
        item->setData(Qt::UserRole, entry.id);
        const bool sameFolder = current >= 0 && entry.folder == m_files->at(current).folder;
        list->insertItem(sameFolder ? nearby++ : list->count(), item);
    }
    if (!list->count()) {
        dialog->deleteLater();
        showToast(tr("文件区没有 SRT 或 WebVTT 字幕"), true);
        return;
    }
    list->setCurrentRow(0);
    connect(search, &QLineEdit::textChanged, dialog, [list, buttons](const QString &text) {
        int first = -1;
        for (int i = 0; i < list->count(); ++i) {
            auto *item = list->item(i);
            item->setHidden(!item->text().contains(text.trimmed(), Qt::CaseInsensitive));
            if (!item->isHidden() && first < 0)
                first = i;
        }
        list->setCurrentRow(first);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(first >= 0);
    });
    connect(dialog, &QDialog::accepted, this, [this, list, source = m_source] {
        if (source != m_source || !list->currentItem())
            return;
        const int i = m_files->indexOf(list->currentItem()->data(Qt::UserRole).toString());
        if (i < 0) {
            showToast(tr("字幕文件已移除"), true);
            return;
        }
        const auto &entry = m_files->at(i);
        if (entry.remote.isEmpty() || QFileInfo(entry.path).isFile())
            loadSubtitle(entry.path);
        else
            loadRemoteSubtitle(entry.remote);
    });
    dialog->open();
}

void VideoTile::cancelSubtitleRead()
{
    if (auto *fs = m_subtitleRead.data()) {
        m_subtitleRead.clear();
        fs->cancel();
        fs->deleteLater();
    }
}

void VideoTile::loadRemoteSubtitle(const QString &remote)
{
    cancelSubtitleRead();
    const auto ref = RemoteRef::parse(remote);
    auto *fs = ref.isValid() ? LocalMediaServer::instance()->openRemote(ref.connectionId, this) : nullptr;
    if (!fs) {
        showToast(tr("无法打开在线字幕"), true);
        return;
    }
    m_subtitleRead = fs;
    connect(fs, &RemoteFs::rangeRead, this, [this, fs, name = ref.path.section('/', -1)]
            (quint64, const QByteArray &data, qint64 total, const QString &error) {
        if (m_subtitleRead != fs)
            return;
        m_subtitleRead.clear();
        fs->deleteLater();
        if (!error.isEmpty()) {
            showToast(error, true);
            return;
        }
        if (total > VideoSubtitles::maxBytes) {
            showToast(tr("字幕文件超过 4 MB"), true);
            return;
        }
        if (total >= 0 && data.size() != total) {
            showToast(tr("在线字幕读取不完整，收到 %1 / %2 字节").arg(data.size()).arg(total), true);
            return;
        }
        if (!m_externalSubtitles.loadData(data, name)) {
            showToast(m_externalSubtitles.errorString(), true);
            return;
        }
        resetSubtitleTiming();
        selectSubtitle(-2);
    });
    fs->readRange(ref.path, 0, VideoSubtitles::maxBytes + 1, 0);
}

void VideoTile::loadSubtitle(const QString &path)
{
    cancelSubtitleRead();
    if (!hasSource()) {
        showToast(tr("请先打开视频"), true);
        return;
    }
    if (!m_externalSubtitles.load(path)) {
        showToast(m_externalSubtitles.errorString(), true);
        return;
    }
    resetSubtitleTiming();
    selectSubtitle(-2);
}

void VideoTile::selectSubtitle(int track)
{
    cancelSubtitleRead();
    if (track != -2 && m_timingDialog)
        m_timingDialog->close();
    m_subtitleTrack = track;
#ifdef VELIX_HAS_MULTIMEDIA
    m_player->setActiveSubtitleTrack(track < 0 ? -1 : track);
#endif
    m_subtitleButton->setProperty("active", track != -1);
    Theme::repolish(m_subtitleButton);
    updateSubtitle();
}

void VideoTile::updateSubtitle()
{
    QString text;
#ifdef VELIX_HAS_MULTIMEDIA
    if (m_subtitleTrack == -2)
        text = m_externalSubtitles.textAt(m_player->position() - m_subtitleOffsetMs);
    else if (m_subtitleTrack >= 0)
        text = m_sink->subtitleText();
#endif
    if (m_subtitle->text() == text)
        return;
    m_subtitle->setText(text);
    layoutSubtitle();
}

void VideoTile::layoutSubtitle()
{
    if (!m_subtitle || !m_picker || !m_bar)
        return;
    const int bottom = (m_bar->isHidden() ? m_surface->height() : m_bar->y()) - 10;
    const int maxWidth = m_surface->width() - 24;
    if (m_subtitle->text().isEmpty() || !m_picker->isHidden() || bottom < 18 || maxWidth < 30) {
        m_subtitle->hide();
        return;
    }
    QFont font = m_subtitle->font();
    font.setPixelSize(qBound(13, m_surface->height() / 23, 42));
    font.setWeight(QFont::DemiBold);
    m_subtitle->setFont(font);
    const int width = qMin(maxWidth, m_subtitle->fontMetrics().size(Qt::TextExpandTabs, m_subtitle->text()).width() + 24);
    const int height = qMin(bottom, m_subtitle->heightForWidth(width) + 2);
    m_subtitle->setGeometry((m_surface->width() - width) / 2, bottom - height, width, height);
    m_subtitle->show();
}

void VideoTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("选择视频…"), this, [this] { showPicker(true); });
    menu->addAction(tr("打开文件…"), this, &VideoTile::openLocalFile);
    auto *subtitles = menu->addMenu(tr("字幕"));
    subtitles->setObjectName("videoSubtitleMenu");
    subtitles->setEnabled(hasSource());
    fillSubtitleMenu(subtitles);
    QAction *snapshot = menu->addAction(tr("截图…"), this, &VideoTile::takeSnapshot);
    snapshot->setEnabled(hasSource());
    menu->addSeparator();
}

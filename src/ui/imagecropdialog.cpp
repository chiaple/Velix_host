#include "ui/imagecropdialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QTransform>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

#include "ui/theme.h"
#include "ui/helptext.h"

namespace {

constexpr int kMargin = 12;            // 图片四周留一点空
constexpr double kZoomPerNotch = 1.1;  // 滚轮一格放大多少
constexpr int kSliderScale = 100;      // 滑条用整数，100 = 1 倍

} // namespace

CropView::CropView(const QPixmap &image, double aspect, QWidget *parent)
    : QWidget(parent)
    , m_image(image)
    , m_aspect(aspect > 0.0 ? aspect : 16.0 / 10.0)
    , m_center(image.width() / 2.0, image.height() / 2.0)
{
    setMinimumSize(480, 320);
    setCursor(Qt::OpenHandCursor);
}

void CropView::setImage(const QPixmap &image)
{
    m_image = image;
    setCrop({});
}

QSizeF CropView::cropSize() const
{
    // zoom = 1 时：长宽比固定的前提下，图片里能放下的最大的框
    const double width = m_image.width();
    const double height = m_image.height();
    QSizeF largest = width / height > m_aspect ? QSizeF(height * m_aspect, height) : QSizeF(width, width / m_aspect);
    return largest / m_zoom;
}

void CropView::clampCenter()
{
    const QSizeF size = cropSize();
    m_center.setX(qBound(size.width() / 2, m_center.x(), m_image.width() - size.width() / 2));
    m_center.setY(qBound(size.height() / 2, m_center.y(), m_image.height() - size.height() / 2));
}

QRectF CropView::crop() const
{
    const QSizeF size = cropSize();
    const QRectF pixels(m_center - QPointF(size.width() / 2, size.height() / 2), size);
    return QRectF(pixels.x() / m_image.width(), pixels.y() / m_image.height(), pixels.width() / m_image.width(),
                  pixels.height() / m_image.height());
}

void CropView::setCrop(const QRectF &crop)
{
    if (crop.isValid() && !crop.isEmpty()) {
        // 从框的宽度反推放大倍数：最大框的宽度 / 现在框的宽度
        m_zoom = 1.0;
        const double largestWidth = cropSize().width();
        m_zoom = qBound(1.0, largestWidth / (crop.width() * m_image.width()), kMaxZoom);
        m_center = QPointF(crop.center().x() * m_image.width(), crop.center().y() * m_image.height());
    } else {
        m_zoom = 1.0;
        m_center = QPointF(m_image.width() / 2.0, m_image.height() / 2.0);
    }
    clampCenter();
    update();
    emit zoomChanged(m_zoom);
}

void CropView::setZoom(double zoom)
{
    zoom = qBound(1.0, zoom, kMaxZoom);
    if (qFuzzyCompare(zoom, m_zoom))
        return;
    m_zoom = zoom;  // 以框的中心为准放大缩小，然后再把框推回图片里面
    clampCenter();
    update();
    emit zoomChanged(m_zoom);
}

QRectF CropView::imageArea() const
{
    const QRectF available = QRectF(rect()).adjusted(kMargin, kMargin, -kMargin, -kMargin);
    QSizeF size = QSizeF(m_image.size()).scaled(available.size(), Qt::KeepAspectRatio);
    QRectF area(QPointF(), size);
    area.moveCenter(available.center());
    return area;
}

QRectF CropView::cropInWidget() const
{
    const QRectF area = imageArea();
    const QRectF c = crop();
    return QRectF(area.x() + c.x() * area.width(), area.y() + c.y() * area.height(), c.width() * area.width(),
                  c.height() * area.height());
}

void CropView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF area = imageArea();
    painter.drawPixmap(area, m_image, QRectF(m_image.rect()));

    // 框外面盖一层半透明的窗口底色，框里面保持原样，一眼看出用的是哪一块
    const QRectF box = cropInWidget();
    QPainterPath outside;
    outside.addRect(area);
    outside.addRect(box);  // 两个矩形叠在一起，默认"奇偶"填充规则下中间那块是空的
    QColor veil = Theme::color(QStringLiteral("windowBg"));
    veil.setAlpha(170);
    painter.fillPath(outside, veil);

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(Theme::color(QStringLiteral("accent")), 2));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(box.adjusted(1, 1, -1, -1));
}

void CropView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_dragging = true;
    m_dragStart = event->position();
    m_dragStartCenter = m_center;
    setCursor(Qt::ClosedHandCursor);
}

void CropView::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_dragging)
        return;
    // 鼠标移动的像素换算成图片像素：图片缩小显示了多少倍，就放大多少倍
    const double scale = m_image.width() / imageArea().width();
    m_center = m_dragStartCenter + (event->position() - m_dragStart) * scale;
    clampCenter();
    update();
}

void CropView::mouseReleaseEvent(QMouseEvent *)
{
    m_dragging = false;
    setCursor(Qt::OpenHandCursor);
}

void CropView::wheelEvent(QWheelEvent *event)
{
    // 往上滚放大(框变小)，往下滚缩小(框变大)。一格是 120(Qt 规定)
    const double notches = event->angleDelta().y() / 120.0;
    setZoom(m_zoom * std::pow(kZoomPerNotch, notches));
}

ImageCropDialog::ImageCropDialog(const QPixmap &source, int rotation, double aspect, const QRectF &crop,
                                 QWidget *parent)
    : QDialog(parent)
    , m_source(source)
    , m_rotation(rotation)
    , m_view(new CropView(source.transformed(QTransform().rotate(rotation)), aspect, this))
    , m_zoom(new QSlider(Qt::Horizontal, this))
{
    setWindowTitle(tr("裁剪背景图"));
    resize(760, 560);

    auto *note = new QLabel(tr("裁剪框的长宽比与主窗口一致，框内部分即为背景显示区域。图片方向不正确时请先旋转；拖动裁剪框调整位置，使用滚轮或下方滑条调整大小"),
                            this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    m_zoom->setRange(kSliderScale, int(CropView::kMaxZoom * kSliderScale));
    auto *reset = new QPushButton(tr("使用整张图片"), this);
    auto *rotateLeft = new QPushButton(tr("逆时针旋转 90°"), this);
    auto *rotateRight = new QPushButton(tr("顺时针旋转 90°"), this);
    auto *zoomRow = new QHBoxLayout;
    zoomRow->addWidget(rotateLeft);
    zoomRow->addWidget(rotateRight);
    zoomRow->addSpacing(12);
    zoomRow->addWidget(new QLabel(tr("放大"), this));
    zoomRow->addWidget(m_zoom, 1);
    zoomRow->addWidget(reset);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    Theme::repolish(buttons->button(QDialogButtonBox::Ok));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addWidget(m_view, 1);
    layout->addLayout(zoomRow);
    layout->addWidget(buttons);

    // 滑条和滚轮两边同步：滚轮改了放大倍数，滑条跟着动；拖滑条，框跟着变。
    // QSignalBlocker：改滑条位置时暂时不发信号，免得两边互相触发
    connect(m_view, &CropView::zoomChanged, this, [this](double zoom) {
        const QSignalBlocker blocker(m_zoom);
        m_zoom->setValue(qRound(zoom * kSliderScale));
    });
    connect(m_zoom, &QSlider::valueChanged, this, [this](int value) { m_view->setZoom(double(value) / kSliderScale); });
    connect(reset, &QPushButton::clicked, this, [this] { m_view->setCrop({}); });
    connect(rotateLeft, &QPushButton::clicked, this, [this] { rotate(-90); });
    connect(rotateRight, &QPushButton::clicked, this, [this] { rotate(90); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    m_view->setCrop(crop);
}

void ImageCropDialog::rotate(int degrees)
{
    m_rotation = ((m_rotation + degrees) % 360 + 360) % 360;  // 保持在 0 ~ 270
    // 每次都从原图转，不在转过的图上再转：转 4 次回到原样，也不会越转越糊
    m_view->setImage(m_source.transformed(QTransform().rotate(m_rotation)));
}

QRectF ImageCropDialog::crop() const
{
    return m_view->crop();
}

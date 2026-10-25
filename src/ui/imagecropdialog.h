#pragma once

#include <QDialog>
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QWidget>

class QSlider;

// 显示图片和裁剪框的那块区域：框的长宽比固定(跟主窗口一样)，拖框移动，滚轮放大缩小。
// 裁剪框用"相对图片的比例"表示：(0, 0, 1, 1) 是整张图，这样跟图片实际多少像素无关
class CropView : public QWidget
{
    Q_OBJECT

public:
    CropView(const QPixmap &image, double aspect, QWidget *parent = nullptr);

    QRectF crop() const;               // 现在框住的部分(相对比例)
    void setCrop(const QRectF &crop);  // 空的或无效的就是"整张图里最大的那一块，居中"

    double zoom() const { return m_zoom; }
    void setZoom(double zoom);  // 1 = 框尽量大；越大框越小(放大看图片的一小块)

    static constexpr double kMaxZoom = 4.0;

signals:
    void zoomChanged(double zoom);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    QSizeF cropSize() const;     // 框的大小(图片像素)
    void clampCenter();          // 框不能跑出图片
    QRectF imageArea() const;    // 图片在这块区域里画在哪(等比缩小放进来)
    QRectF cropInWidget() const; // 框画在哪

    QPixmap m_image;
    double m_aspect;           // 框的宽 / 高
    QPointF m_center;          // 框的中心(图片像素)
    double m_zoom = 1.0;
    bool m_dragging = false;
    QPointF m_dragStart;       // 按下时鼠标在哪(控件坐标)
    QPointF m_dragStartCenter; // 按下时框的中心
};

// 裁剪背景图：拖框选用哪一块，滑条或滚轮调框的大小。框的长宽比跟主窗口一样，所以框住什么，背景就显示什么
class ImageCropDialog : public QDialog
{
    Q_OBJECT

public:
    ImageCropDialog(const QPixmap &image, double aspect, const QRectF &crop, QWidget *parent = nullptr);

    QRectF crop() const;

private:
    CropView *m_view;
    QSlider *m_zoom;
};

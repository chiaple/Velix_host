#include "ui/imagetile.h"
#include "ui/theme.h"
#include <QPainter>
#include <QMenu>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QComboBox>
#include <QFileDialog>
#include <QMessageBox>

class ImageView : public QWidget
{
public:
    using QWidget::QWidget;
    QImage image;
    QImage original;
    int fit = 0;
    bool gray = false;
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        if (image.isNull()) {
            painter.setPen(Theme::color(QStringLiteral("mutedText")));
            painter.drawText(rect(), Qt::AlignCenter, tr("等待图像帧\n请连接设备，或开启测试数据的实时图像"));
            return;
        }
        QSize size = image.size();
        if (fit != 2)
            size.scale(this->size(), fit == 0 ? Qt::KeepAspectRatio : Qt::IgnoreAspectRatio);
        const QRect target(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, image);
    }
};

ImageTile::ImageTile(const QString &title, QWidget *parent)
    : Tile(title, parent), m_view(new ImageView(this))
{
    setContent(m_view);
    enableSettings();
}

void ImageTile::receiveImage(int id, const QImage &image)
{
    if (id != m_id || m_paused || image.isNull())
        return;
    m_view->original = image;
    m_view->image = m_view->gray ? image.convertToFormat(QImage::Format_Grayscale8) : image;
    m_view->update();
}

QImage ImageTile::currentImage() const { return m_view->image; }

QJsonObject ImageTile::saveSettings() const
{
    return {{"imageId", m_id}, {"fit", m_view->fit}, {"gray", m_view->gray}};
}

void ImageTile::loadSettings(const QJsonObject &settings)
{
    m_id = qBound(0, settings.value("imageId").toInt(), 255);
    m_view->fit = qBound(0, settings.value("fit").toInt(), 2);
    m_view->gray = settings.value("gray").toBool();
    m_view->original = {};
    m_view->image = {};
    m_view->update();
}

void ImageTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("实时图像设置"));
    auto *form = new QFormLayout(&dialog);
    auto *id = new QSpinBox(&dialog);
    id->setRange(0, 255);
    id->setValue(m_id);
    form->addRow(tr("图像编号"), id);
    auto *fit = new QComboBox(&dialog);
    fit->addItems({tr("保持比例"), tr("拉伸填满"), tr("原始大小")});
    fit->setCurrentIndex(m_view->fit);
    form->addRow(tr("显示方式"), fit);
    auto *effects = new QComboBox(&dialog);
    effects->addItems({tr("原图"), tr("灰度")});
    effects->setCurrentIndex(m_view->gray ? 1 : 0);
    form->addRow(tr("图像效果"), effects);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted) {
        if (m_id != id->value()) {
            m_view->original = {};
            m_view->image = {};
        }
        m_id = id->value();
        m_view->fit = fit->currentIndex();
        m_view->gray = effects->currentIndex() == 1;
        m_view->image = m_view->gray ? m_view->original.convertToFormat(QImage::Format_Grayscale8) : m_view->original;
        m_view->update();
    }
}

void ImageTile::fillContextMenu(QMenu *menu)
{
    auto *pause = menu->addAction(tr("暂停画面"));
    pause->setCheckable(true);
    pause->setChecked(m_paused);
    connect(pause, &QAction::toggled, this, [this](bool on) { m_paused = on; });
    auto *save = menu->addAction(tr("保存当前帧…"), this, [this] {
        const QString file = QFileDialog::getSaveFileName(this, tr("保存当前帧"), {}, tr("PNG 图片 (*.png)"));
        if (!file.isEmpty() && !m_view->image.save(file, "PNG"))
            QMessageBox::warning(this, tr("保存图片"), tr("图片保存失败"));
    });
    save->setEnabled(!m_view->image.isNull());
    menu->addSeparator();
}

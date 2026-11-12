#pragma once
#include "ui/tile.h"
#include <QImage>

class ImageView;

// 每个控件绑定一路图像编号；仅保留最新帧，不积压视频。
class ImageTile : public Tile
{
    Q_OBJECT
public:
    explicit ImageTile(const QString &title, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("image"); }
    QSize defaultGridSize() const override { return {100, 60}; }
    void receiveImage(int id, const QImage &image);
    QImage currentImage() const;
protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
private:
    ImageView *m_view;
    int m_id = 0;
    bool m_paused = false;
};

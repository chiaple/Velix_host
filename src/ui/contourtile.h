#pragma once
#include "ui/tile.h"
#include <QImage>
#include <QPointF>
#include <QVector>
class ContourView;
template <typename Result> class LatestComputation;
class ContourTile : public Tile
{
    Q_OBJECT
public:
    explicit ContourTile(const QString &title, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("imagecontour"); }
    QSize defaultGridSize() const override { return {100, 60}; }
    void receiveImage(int id, const QImage &image);
    QVector<QPointF> points() const;
protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
private:
    void rebuild();
    ContourView *m_view;
    LatestComputation<QVector<QPointF>> *m_computation = nullptr;
    QImage m_latest;
    int m_id = 0;
    int m_threshold = 128;
    int m_samples = 1024;
    bool m_dark = true;
};

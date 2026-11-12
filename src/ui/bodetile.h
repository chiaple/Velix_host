#pragma once
#include "ui/tile.h"
#include "analysis/frequencyresponse.h"
class QLabel;
class BodePlot;
class BodeTile : public Tile
{
    Q_OBJECT
public:
    explicit BodeTile(const QString &title, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("bode"); }
    QSize defaultGridSize() const override { return {120, 85}; }
    QSize minimumGridSize() const override { return {60, 50}; }
    FrequencyResponse::Result response() const { return m_response; }
protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    void titleSizeChanged(const QSize &size) override;
private:
    void recalculate();
    void exportCsv();
    FrequencyResponse::Model m_model;
    FrequencyResponse::Result m_response;
    BodePlot *m_magnitude;
    BodePlot *m_phase;
    QLabel *m_summary;
};

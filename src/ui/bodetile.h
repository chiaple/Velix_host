#pragma once
#include "ui/tile.h"
#include "analysis/frequencyresponse.h"
#include "analysis/measuredresponse.h"
#include <optional>
class QLabel;
class QHBoxLayout;
class BodePlot;
class ChannelStore;
class TimeWindow;
class FrameRateMeter;
class QTimer;
template <typename Result> class LatestComputation;
class BodeTile : public Tile
{
    Q_OBJECT
public:
    explicit BodeTile(const QString &title, QWidget *parent = nullptr);
    void setDataContext(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter);
    QString typeName() const override { return QStringLiteral("bode"); }
    QSize defaultGridSize() const override { return {120, 85}; }
    QSize minimumGridSize() const override { return {60, 50}; }
    FrequencyResponse::Result response() const { return m_response; }
    const MeasuredResponse::Result &measuredResponse() const { return m_measured; }
    QByteArray responseCsv() const;
signals:
    void measurementReady();
protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    void titleSizeChanged(const QSize &size) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
private:
    struct Key {
        qint64 first = 0;
        qsizetype count = 0;
        double rate = 0;
        quint64 inputRevision = 0, outputRevision = 0;
        bool operator==(const Key &other) const {
            return first == other.first && count == other.count && rate == other.rate
                && inputRevision == other.inputRevision && outputRevision == other.outputRevision;
        }
    };
    struct Analysis { Key key; MeasuredResponse::Result result; };
    void recalculate();
    void updatePlots();
    void invalidateMeasured();
    void refreshMeasured(bool force = false);
    double sampleRate() const;
    void exportCsv();
    void editSettings(bool preferMeasured);
    FrequencyResponse::Model m_model;
    FrequencyResponse::Result m_response, m_modelResponse;
    MeasuredResponse::Result m_measured;
    MeasuredResponse::Options m_options;
    QString m_mode = QStringLiteral("model");
    int m_input = 0, m_output = 1;
    double m_manualRate = 0;
    ChannelStore *m_store = nullptr;
    TimeWindow *m_window = nullptr;
    FrameRateMeter *m_meter = nullptr;
    QTimer *m_timer;
    LatestComputation<Analysis> *m_analysis;
    std::optional<Key> m_lastRequested, m_applied;
    BodePlot *m_magnitude;
    BodePlot *m_phase;
    QLabel *m_summary;
    QHBoxLayout *m_summaryRow;
};

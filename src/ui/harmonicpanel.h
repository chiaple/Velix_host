#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QSet>
#include <functional>
#include <optional>
#if !defined(Q_OS_WASM)
template<typename T> class QFutureWatcher;
#endif
#include "analysis/harmonicdecomposition.h"
class ChannelStore;
class TimeWindow;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;
class QCheckBox;
class QTableWidget;
class QLabel;
class QSplitter;
class QTimer;
class HarmonicPlot;
class HarmonicPanel : public QWidget
{
    Q_OBJECT
public:
    HarmonicPanel(ChannelStore *store, TimeWindow *window, std::function<QList<int>()> channels,
                  std::function<double()> rate, QWidget *parent = nullptr);
    QJsonObject saveSettings() const;
    void loadSettings(const QJsonObject &json);
    void refresh(bool force = false);
    void channelRemoved(int index);
    void channelInserted(int index);
    HarmonicDecomposition::Result result() const { return m_result; }
    bool isAnalyzing() const { return m_running; }
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    struct Request {
        std::vector<float> samples;
        double rate = 0, fundamental = 0;
        int order = 9;
        quint64 revision = 0;
    };
    struct Bundle {
        HarmonicDecomposition::Result result;
        QVector<QVector<double>> waves;
    };
    static Bundle calculate(const Request &request);
    void startAnalysis(Request request);
    void finishAnalysis(Bundle bundle, quint64 revision);
    void updateTable();
    void redraw();
    bool m_running = false;
    quint64 m_revision = 0, m_runningRevision = 0;
    std::optional<Request> m_pending;
    QVector<QVector<double>> m_waves;
#if !defined(Q_OS_WASM)
    QFutureWatcher<Bundle> *m_watcher;
#endif
    ChannelStore *m_store;
    TimeWindow *m_window;
    std::function<QList<int>()> m_channels;
    std::function<double()> m_rate;
    QComboBox *m_source;
    QDoubleSpinBox *m_fundamental;
    QSpinBox *m_order;
    QCheckBox *m_components;
    QCheckBox *m_residual;
    QTableWidget *m_table;
    QLabel *m_status;
    HarmonicPlot *m_plot;
    QSplitter *m_splitter;
    QTimer *m_timer = nullptr;
    QSet<int> m_selected;
    HarmonicDecomposition::Result m_result;
    int m_channel = -1, m_lastChannel = -2;
    qint64 m_lastFirst = -1, m_lastCount = -1;
    double m_lastRate = 0;
};

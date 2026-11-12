#pragma once
#include <QWidget>
#include <QJsonObject>
#include <QSet>
#include <functional>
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
private:
    void redraw();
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
    QSet<int> m_selected;
    HarmonicDecomposition::Result m_result;
    int m_channel = -1, m_lastChannel = -2;
    qint64 m_lastFirst = -1, m_lastCount = -1;
    double m_lastRate = 0;
};

#pragma once

#include "ui/tile.h"

class QMenu;
class QSplitter;
class QToolButton;
class ChannelStore;
class FrameRateMeter;
class SpectrumView;
class TimeWindow;
class WaveformView;

// 波形控件：标题栏有"通道"菜单，每个波形图独立选择显示哪些通道。
// 点「频域」在波形下面显示频谱，中间的分隔条可以上下拖；⚙ 里设置频谱的采样率和纵轴
class WaveformTile : public Tile
{
    Q_OBJECT

public:
    WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                 QWidget *parent = nullptr);

    WaveformView *view() const { return m_view; }
    SpectrumView *spectrum() const { return m_spectrum; }

    QString typeName() const override { return QStringLiteral("waveform"); }
    QSize defaultGridSize() const override { return {24, 12}; }  // 满宽，12 行高
    QSize minimumGridSize() const override;                     // 显示频谱时要高一点

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    // 鼠标进出整个控件(包括标题栏)：进来时图上才显示帧率、采样率这些，平时让给曲线
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void rebuildChannelMenu();
    void setSpectrumShown(bool shown);

    ChannelStore *m_store;
    FrameRateMeter *m_meter;
    WaveformView *m_view;
    SpectrumView *m_spectrum;
    QSplitter *m_splitter;
    QToolButton *m_spectrumButton;
    QMenu *m_channelMenu;

    double m_spectrumShare = 0.45;  // 频谱占多少高度，拖分隔条会变，存进布局
};

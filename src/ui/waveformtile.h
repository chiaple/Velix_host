#pragma once

#include "ui/tile.h"

class QMenu;
class QSplitter;
class QAction;
class QPushButton;
class ChannelStore;
class FrameRateMeter;
class SpectrumView;
class HarmonicPanel;
class TimeWindow;
class WaveformView;

// 波形控件：左上角的标签不显示控件名，显示这个图正在画的通道(带颜色的小方块)，没选通道时显示「待绑定」；
// 按住标签拖动，双击标签弹出选通道的菜单。
// 右键菜单里「通道」独立选择这个图显示哪些通道；
// 勾上「频域」在波形下面显示频谱，中间的分隔条可以上下拖；「设置…」里设置频谱的采样率和纵轴
class WaveformTile : public Tile
{
    Q_OBJECT

public:
    WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                 QWidget *parent = nullptr);

    WaveformView *view() const { return m_view; }
    SpectrumView *spectrum() const { return m_spectrum; }
    HarmonicPanel *decomposition() const { return m_decomposition; }

    QString typeName() const override { return QStringLiteral("waveform"); }
    QSize defaultGridSize() const override { return {240, 60}; }  // 满宽，300 像素高
    QSize minimumGridSize() const override;                     // 显示频谱时要高一点
    // 一句话说这个图在画什么(纯文字)：「正弦、余弦」「显示全部通道」「还没选通道」。「添加到波形」菜单里用
    QString channelSummary() const;

protected:
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void fillContextMenu(QMenu *menu) override;
    QPoint titlePosition(const QSize &titleSize) const override;  // 名字放在绘图区左上角，不压坐标轴数字
    QString titleText() const override;  // 标签显示正在画的通道
    bool canRename() const override { return false; }  // 标签不显示控件名，改了也看不到
    void titleDoubleClicked() override;  // 双击标签：选通道
    void titleSizeChanged(const QSize &size) override;
    // 鼠标进出整个控件：进来时藏起名字和帧率、采样率，方便细看波形；出去再显示
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void rebuildChannelMenu();
    QRect titleHotZone() const;  // 鼠标在这一块里时名字露出来(可以按住拖动)
    void updateInfoHover(const QPoint &tilePos);
    void setSpectrumShown(bool shown);
    void updateAnalysisSizes();
    // 参考波形：读 CSV 放到图上。anchor 是参考第 0 帧放在第几帧；失败返回 false，原因写进 error
    bool loadReference(const QString &path, qint64 anchor, QString *error);
    QString m_referencePath;  // 存进布局，下次打开还在
    void updateBindingButton();
    void resizeEvent(QResizeEvent *event) override;
    QPushButton *m_bindButton = nullptr;

    ChannelStore *m_store;
    FrameRateMeter *m_meter;
    WaveformView *m_view;
    SpectrumView *m_spectrum;
    HarmonicPanel *m_decomposition;
    QAction *m_decompositionAction;
    QSplitter *m_splitter;
    QAction *m_spectrumAction;  // 右键菜单里的「频域」，可勾选；勾没勾就是频谱显不显示
    QAction *m_harmonicsAction; // 右键菜单里的「谐波表(THD)」：勾上会顺带把频谱打开
    QAction *m_cursorAction;
    QAction *m_measureAction;   // 右键菜单里的「自动测量」：这个图自己的开关，存进布局
    QAction *m_triggerAction;   // 右键菜单里的「触发」：勾选状态跟着 TimeWindow(所有波形图共用一个触发)
    TimeWindow *m_window;
    QAction *m_pointsAction;    // 右键菜单里的「只画点」：不画两点之间的连线    // 右键菜单里的「测量游标」，勾选状态跟着 TimeWindow(所有波形图一起开关)
    QMenu *m_channelMenu;

    double m_decompositionShare = 0.55;
    double m_spectrumShare = 0.45;  // 频谱占多少高度，拖分隔条会变，存进布局
};

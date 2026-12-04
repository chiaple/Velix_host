#pragma once

#include "ui/tile.h"

#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QUrl>

#include <memory>

class FileStore;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QTimer;
class QToolButton;
class QGraphicsOpacityEffect;
class QVariantAnimation;
class QMediaPlayer;
class QAudioOutput;
class QVideoSink;
class VideoSurface;
class VideoControlBar;
struct VideoFrameState;

// 视频播放器：软件自己解码(Qt Multimedia，FFmpeg 后端)，画面画在普通部件上，不用原生视图。
// 解码在播放器自己的线程，转成图片、缩放到控件大小在后台线程，界面线程只画一张已经缩放好的图，
// 不拖慢示波器的刷新。
// 播放源：文件区里的视频(本机文件；没下载的在线文件经 LocalMediaServer 在线播放)、打开本机文件、在线地址。
// 设置跟原来网页版的视频播放器扩展同样的键(prefs、positions)，旧布局里的扩展控件直接换成这个
class VideoTile : public Tile
{
    Q_OBJECT

public:
    explicit VideoTile(const QString &title, FileStore *files, QWidget *parent = nullptr);
    ~VideoTile() override;

    static QString legacyTypeName() { return QStringLiteral("custom:velix.video-player.player"); }
    // 布局里的旧类型(网页版扩展、更早的同名自定义控件)是不是这个控件
    static bool isLegacyType(const QString &type);
    static bool isVideoFileName(const QString &name);

    QString typeName() const override { return QStringLiteral("video"); }
    QSize defaultGridSize() const override { return {96, 60}; }
    QSize minimumGridSize() const override { return {24, 16}; }

    bool hasSource() const { return m_source.isValid(); }
    QString sourceLabel() const { return m_sourceLabel; }
    QImage currentFrame() const;  // 正在显示的画面(缩放过的)

    // 按缩放、镜像转换一帧：后台线程用，测试也用
    static QImage scaleFrame(const QImage &frame, const QSize &target, bool cover, bool mirror);
    // 上下的渐进毛玻璃：靠边最模糊、往中间渐渐透明(后台线程用，测试也用)
    static QImage glassStrip(const QImage &strip, int extent, int skip, bool fromTop, qreal dpr);

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
    // 名字跟控制栏一起淡入淡出(见 setTitleOpacity)：对基类来说一直显示，透明度由这里管
    bool isTitleAlwaysShown() const override { return true; }

public:
    bool isInHeader(const QPoint &pos) const override;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildPicker();
    void buildControls();
    void layoutOverlays();
    void refreshFileList();
    void applyPrefs();

    bool playFileEntry(const QString &id, bool autoplay = true);
    void openLocalFile();
    void playUrlFromInput();
    void loadSource(const QUrl &url, const QString &key, const QString &label, bool autoplay);
    void handlePlayRequest(const QJsonObject &request);

    void togglePlay();
    void seekBy(qint64 ms);
    void stepFrame(int direction);
    void takeSnapshot();
    void showPicker(bool show);
    void showToast(const QString &text, bool error = false);
    void showControls();
    void scheduleHideControls();
    void setOverlayShown(bool shown, bool immediately = false);
    void applyOverlayOpacity(double opacity);
    void setGlassActive(bool active);
    void setTitleOpacity(double opacity);
    void syncTitleWithoutOverlay(bool hovered);
    void savePosition();
    void requestRatio();
    void updatePlayButton();
    void refreshStateIcons();
    void updateTimeLabels();
    void frameReady();

    FileStore *m_files;
    VideoSurface *m_surface;
    VideoControlBar *m_bar = nullptr;
    QWidget *m_picker = nullptr;
    QListWidget *m_fileList = nullptr;
    QLabel *m_fileHint = nullptr;
    QLineEdit *m_urlInput = nullptr;
    QPushButton *m_backButton = nullptr;
    QLabel *m_toast = nullptr;
    QTimer *m_toastTimer = nullptr;
    QTimer *m_hideTimer = nullptr;
    QVariantAnimation *m_fade = nullptr;
    QGraphicsOpacityEffect *m_barOpacity = nullptr;
    QGraphicsOpacityEffect *m_titleOpacity = nullptr;
    bool m_overlayShown = false;

    QToolButton *m_playButton = nullptr;
    QToolButton *m_loopButton = nullptr;
    QToolButton *m_mirrorButton = nullptr;
    QToolButton *m_fitButton = nullptr;
    QToolButton *m_ratioButton = nullptr;
    QToolButton *m_muteButton = nullptr;
    QSlider *m_seek = nullptr;
    QSlider *m_volume = nullptr;
    QComboBox *m_rate = nullptr;
    QLabel *m_timeLabel = nullptr;
    QLabel *m_durationLabel = nullptr;
    QHBoxLayout *m_buttonRow = nullptr;
    QList<QWidget *> m_collapsible;  // 控件窄时依次收起

    QMediaPlayer *m_player = nullptr;
    QAudioOutput *m_audio = nullptr;
    QVideoSink *m_sink = nullptr;
    std::shared_ptr<VideoFrameState> m_state;

    // 偏好：跟网页版同名，旧布局原样读
    double m_volumeLevel = 0.8;
    bool m_muted = false;
    bool m_loop = false;
    double m_playbackRate = 1.0;
    bool m_cover = false;
    bool m_mirror = false;
    bool m_lockRatio = true;
    QString m_lastUrl;
    QString m_lastFileId;
    QJsonObject m_positions;  // key → {t, at}

    QUrl m_source;
    QString m_sourceKey;    // positions 里的键：file:<编号> / src:<名字>
    QString m_sourceLabel;  // 显示的名字
    bool m_autoplay = false;
    bool m_seeking = false;
    bool m_ratioRequested = false;
    bool m_ratioOnShow = false;
    bool m_mediaOpened = false;  // 这个视频打开后的处理做过了  // 要调比例时控件还没显示：显示后再调
    qint64 m_pendingSeekMs = -1;
    qint64 m_lastPositionSave = 0;
    qint64 m_lastScrub = 0;      // 拖进度条时上次跳的时间
    qint64 m_seekTargetMs = 0;   // 刚松开进度条时跳到的位置
    qint64 m_seekHoldUntil = 0;  // 这之前进度条不跟播放器报的位置走(0 = 不用等)
    bool m_restoredFromSettings = false;
    QString m_restoreFileId;  // 打开布局时要接着放、文件区还没读进来的文件
};

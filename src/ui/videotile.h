#pragma once

#include "ui/tile.h"
#include "ui/videosubtitles.h"

#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QUrl>

#include <memory>

class FileStore;
class RemoteFs;
class QComboBox;
class QDialog;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QTimer;
class QToolButton;
class QGraphicsOpacityEffect;
class QMediaPlayer;
class QAudioOutput;
class QVideoFrame;
class QVideoSink;
class QThreadPool;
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
    QImage currentFrame() const;
    // 播放文件区里的一个视频(文件管理器控件双击时用)；找不到、不存在返回 false 并提示
    bool playFile(const QString &fileId) { return playFileEntry(fileId, true); }
    // 正在加载 / 缓冲(画面中央显示加载圈)
    bool isBusy() const;
    QString busyText() const { return m_pendingBusyText; }

    // 按缩放、镜像转换一帧：后台线程用，测试也用
    static QImage scaleFrame(const QImage &frame, const QSize &target, bool cover, bool mirror);
    // 上下的渐进毛玻璃：靠边最模糊、往中间渐渐透明(后台线程用，测试也用)
    static QImage glassStrip(const QImage &strip, int extent, int skip, bool fromTop, qreal dpr);
    // 选择视频时按钮那一栏(around)周围的渐进毛玻璃：frame 是缩放好的画面(带设备像素比，在 size 里居中)，
    // 返回的一块按逻辑大小摆(大的按一半分辨率算，设备像素比 0.5)，offset 是它在控件里的位置(后台线程用，测试也用)
    static QImage pickerGlass(const QImage &frame, const QSize &size, const QRect &around, const QColor &tint,
                              QPoint *offset = nullptr);

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
    // 名称跟控制栏一样，鼠标移上来才显示(一起淡入淡出)，平时不挡画面
    ChromeMode defaultTitleMode() const override { return ChromeMode::Hover; }
    void chromeOpacityChanged(double opacity) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildPicker();
    void buildControls();
    void fillSubtitleMenu(QMenu *menu);
    void editSubtitleTiming();
    void resetSubtitleTiming();
    void chooseSubtitleEntry();
    void cancelSubtitleRead();
    void loadRemoteSubtitle(const QString &remote);
    void loadSubtitle(const QString &path);
    void selectSubtitle(int track);
    void updateSubtitle();
    void layoutSubtitle();
    void layoutOverlays();
    void refreshFileList();
    void applyPrefs();

    bool playFileEntry(const QString &id, bool autoplay = true);
    void openLocalFile();
    void playUrlFromInput();
    void loadSource(const QUrl &url, const QString &key, const QString &label, bool autoplay);
    void handleMediaOpened();
    void handlePlayRequest(const QJsonObject &request);

    void togglePlay();
    void seekBy(qint64 ms);
    void stepFrame(int direction);
    // 文件区同一文件夹里的上一个 / 下一个视频(按文件名)；没有返回空
    QString adjacentVideo(int direction) const;
    void playAdjacent(int direction);
    bool sourceIsFileEntry() const;  // 正在放的是文件区里的视频(不是拖进来的、网址)
    void updateFavoriteButton();
    void takeSnapshot();
    void showPicker(bool show);
    void showToast(const QString &text, bool error = false);
    void setBusy(const QString &text);  // 空字符串收起加载圈
    void showControls();
    void scheduleHideControls();
    void setGlassActive(bool active);
    void updatePickerGlass();
    void savePosition();
    void requestRatio();
    void updatePlayButton();
    void refreshStateIcons();
    void updateTimeLabels();
    void convertFrameOnGuiThread(const QVideoFrame &frame);
    void frameReady();

    FileStore *m_files;
    VideoSurface *m_surface;
    VideoControlBar *m_bar = nullptr;
    QWidget *m_picker = nullptr;
    QListWidget *m_fileList = nullptr;
    QLineEdit *m_urlInput = nullptr;
    QPushButton *m_backButton = nullptr;
    QLabel *m_subtitle = nullptr;
    QToolButton *m_subtitleButton = nullptr;
    VideoSubtitles m_externalSubtitles;
    QPointer<QDialog> m_timingDialog;
    qint64 m_subtitleOffsetMs = 0; // 正值延后显示，不改变播放位置或原字幕文件
    QPointer<RemoteFs> m_subtitleRead;
    int m_subtitleTrack = -1; // -1 关闭，-2 外挂，非负为内嵌轨道编号
    QLabel *m_toast = nullptr;
    QTimer *m_toastTimer = nullptr;
    QTimer *m_busySpin = nullptr;
    QTimer *m_busyDelay = nullptr;
    QString m_pendingBusyText;
    QTimer *m_hideTimer = nullptr;
    QGraphicsOpacityEffect *m_barOpacity = nullptr;

    QToolButton *m_playButton = nullptr;
    QToolButton *m_loopButton = nullptr;
    QToolButton *m_favoriteButton = nullptr;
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
    QThreadPool *m_converter = nullptr;  // 这个控件专用的画面转换线程(见 VideoFrameState::converter)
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
    QSize m_ratioSize;  // 按哪个画面大小调过比例(换视频时清空)
    bool m_ratioOnShow = false;
    bool m_mediaOpened = false;  // 这个视频打开后的处理做过了  // 要调比例时控件还没显示：显示后再调
    bool m_guiNullFrameLogged = false;
    qint64 m_pendingSeekMs = -1;
    qint64 m_lastPositionSave = 0;
    qint64 m_lastScrub = 0;      // 拖进度条时上次跳的时间
    qint64 m_seekTargetMs = 0;   // 刚松开进度条时跳到的位置
    qint64 m_seekHoldUntil = 0;  // 这之前进度条不跟播放器报的位置走(0 = 不用等)
    bool m_restoredFromSettings = false;
    QString m_restoreFileId;  // 打开布局时要接着放、文件区还没读进来的文件
};

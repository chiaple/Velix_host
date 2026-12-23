#pragma once

#include <QFrame>
#include <QJsonObject>
#include <QJsonValue>
#include <QRect>
#include <QSize>

class QGraphicsOpacityEffect;
class QLabel;
class QMenu;
class QTimer;
class QToolButton;
class QVBoxLayout;
class QVariantAnimation;
class TimeWindow;

// 工作台里的一块控件：内容占满整块，没有单独的标题栏。
// 每个控件都有、子类去不掉的三样：左上角的名称标签(按住拖动、双击改名；标签上显示什么由子类定，
// 示波器显示正在画的通道)、右上角的 ✕、右下角的缩放把手。它们平时显不显示是统一的设置
// (右键「显示」，每种控件有自己的默认值)，鼠标移上来 / 移开时一起淡入淡出。
// 控件自己的操作(波形的通道、频域，各种设置)都在右键菜单里。
// 波形、按钮、数值显示都继承它，以后的滑条、仪表盘也一样。
// 页面(TileCanvas)只认 Tile，不关心具体是哪一种：用虚函数问它类型名、默认尺寸、怎么存取设置
class Tile : public QFrame
{
    Q_OBJECT

public:
    explicit Tile(const QString &title, QWidget *parent = nullptr);

    // 名称标签、✕ 和缩放把手平时怎么显示
    enum class ChromeMode { Always, Hover, Never };
    ChromeMode titleMode() const { return m_titleModeSet ? m_titleMode : defaultTitleMode(); }
    ChromeMode controlsMode() const { return m_controlsMode; }  // ✕ 和缩放把手：Always 或 Hover
    void setTitleMode(ChromeMode mode);
    void setControlsMode(ChromeMode mode);
    double chromeOpacity() const { return m_chromeOpacity; }  // 鼠标移上来才显示的那些现在的透明度 0 ~ 1

    QString title() const;
    void setTitle(const QString &title);

    // 类型名，保存布局时写进 JSON，恢复时按它创建对应的控件，比如 "waveform"、"button"
    virtual QString typeName() const = 0;

    // 尺寸都以"格"为单位
    virtual QSize defaultGridSize() const = 0;
    virtual QSize minimumGridSize() const { return {20, 10}; }

    // 在页面网格里占的格子，由页面负责摆放
    QRect gridRect() const { return m_gridRect; }
    void setGridRect(const QRect &cells) { m_gridRect = cells; }
    void setLayoutLocked(bool locked);
    bool isLayoutLocked() const { return m_layoutLocked; }
    // 在独立窗口里(拖出了主窗口)：右键是「放回工作台」。由页面设
    void setFloating(bool floating);
    bool isFloating() const { return m_floating; }
    // 正在换地方(拖出主窗口、放进 / 拿出独立窗口)：这期间的藏起来是暂时的，视频这类不要因此暂停。
    // 由页面设，控件重新显示时自动清掉
    void setRelocating(bool relocating) { m_relocating = relocating; }
    // 所有示波器共用的时间窗口，由页面设。数值类控件靠它在暂停时也停在同一刻(见 displayLag)
    void setTimeWindow(const TimeWindow *window) { m_timeWindow = window; }
    bool isRelocating() const { return m_relocating; }

    // 鼠标位置(控件自己的坐标)是不是在名字标签上或者四周的边上：页面靠它判断"按住这里可以拖动"。
    // 仪表这种整块都不响应点击的，子类让 isDragAnywhere 返回 true，按住哪里都能拖
    virtual bool isInHeader(const QPoint &pos) const;
    // 按鼠标位置决定名字、✕、缩放把手该不该出来：在顶上那一条或者右下角把手附近才出来，别处藏起来。
    // 平时由定时器按鼠标实际位置调(见 setChromeRevealDelay)；测试里可以直接给坐标，不用真的移鼠标
    void updateChromeHover(const QPoint &pos);
    QWidget *resizeGrip() const { return m_grip; }
    QSize contentAreaSize() const;  // 放内容的那块(去掉边框和内边距)，按长宽比调整大小时用
    // 锁定内容的长宽比(宽 / 高)：拖动缩放时高度跟着宽度走。0 = 不锁定
    void setAspectLock(double ratio) { m_aspectLock = ratio > 0 ? ratio : 0.0; }
    double aspectLock() const { return m_aspectLock; }

    // 保存 / 恢复布局：基类负责类型、标题、位置，子类只管自己的设置(saveSettings / loadSettings)
    QJsonObject toJson() const;
    void loadJson(const QJsonObject &json);

signals:
    void closeRequested(Tile *tile);
    void floatToggleRequested(Tile *tile);  // 右键「在独立窗口中打开」/「放回工作台」
    void titleTextChanged(const QString &title);  // 名称变了：独立窗口的窗口标题跟着改
    void minimumGridSizeChanged();                  // 最小尺寸变了(比如波形打开了频谱)，页面会试着把控件拉大
    // 内容想要这个长宽比(宽 / 高，比如视频画面)：页面按网格调整控件大小，挡住了就改宽度；可以撤销
    void aspectRatioRequested(double ratio);
    void commandRequested(const QByteArray &data);  // 按钮这类控件要发命令给设备
    // 按住拖动把手(见 setDragHandle)移动了：页面照着拖。globalStart 是按下时鼠标的位置(屏幕坐标)
    void handleDragStarted(Tile *tile, const QPoint &globalStart);
    void handleDragMoved(const QPoint &globalPos);
    void handleDragFinished();

protected:
    // protected：只有子类能调用，外面用不到
    void enableSettings();  // 右键菜单里加一项「设置…」，点了调用 openSettings()
    void setContent(QWidget *content);

    // 名字、✕ 平时藏着，鼠标在控件顶上停 ms 毫秒才显示(0 = 现在这样：一移进来就显示)。
    // 想让顶上那一条让给内容的控件用(参数表)，500 左右比较自然
    void setChromeRevealDelay(int ms);

    // 是否允许从控件四周 8px 的边拖动。默认允许；3D 轨迹只允许左上角图例把手
    virtual bool allowsEdgeDrag() const { return true; }

    // 名字标签上显示什么。默认是控件名；波形图换成它正在画的通道。标签按 HTML 显示(可以带颜色的小方块)，
    // 普通文字里的 < & 要转义(toHtmlEscaped)。
    // 显示的东西变了，子类调 refreshTitle() 重新取
    virtual QString titleText() const { return m_name.toHtmlEscaped(); }
    void refreshTitle();
    // 能不能改名。标签上不显示控件名的(波形图)，改了也看不到，就不给改：右键没有「改名…」
    virtual bool canRename() const { return true; }
    // 双击名字标签：默认改名，子类可以换成别的(波形图：弹出选通道的菜单)
    virtual void titleDoubleClicked();
    void setTitleToolTip(const QString &tip);

    // 名称标签默认怎么显示：按钮上写着字、仪表数字下面写着通道名，默认不显示；
    // 开关、下拉框旁边写着字，默认鼠标移上来才显示。用户可以在右键「显示」里改
    virtual ChromeMode defaultTitleMode() const { return ChromeMode::Always; }
    // 名称标签能不能设成别的显示方式：3D 轨迹的名称标签是唯一的拖动把手，不能藏
    virtual bool titleModeConfigurable() const { return true; }
    // 鼠标移上来才显示的东西淡入淡出时，每一步都会调。子类自己的悬浮层(视频控制栏)跟着一起变
    virtual void chromeOpacityChanged(double) {}
    virtual void titleChanged(const QString &) {}  // 名称变了(改名、读布局、setTitle)
    // 鼠标还在控件上，但暂时把「鼠标移上来才显示」的东西都藏起来(视频播放中一会儿没动鼠标)
    void setChromeIdle(bool idle);
    // true：按住控件哪里都能拖(仪表：表盘本身不响应点击)
    virtual bool isDragAnywhere() const { return false; }
    // 拖动把手：本身要响应点击的子控件(按钮)，按下后移动超过几个像素才算拖动，
    // 拖了就不算点击(松手不发命令)；按下不动直接松开，照常是一次点击
    void setDragHandle(QWidget *handle);

    // 名字标签放在哪：返回标签左上角在控件里的坐标。默认是内容的左上角，子类可以换个不挡东西的地方
    virtual QPoint titlePosition(const QSize &titleSize) const;
    // 名字标签的大小变了(改名了)。波形图靠它把左上角的提示往右让
    virtual void titleSizeChanged(const QSize &) {}
    QSize titleSize() const;
    // 暂时藏起名字(波形图：鼠标在图上时藏起来，方便看波形)。藏起来时也不能按住名字拖动
    void setTitleSuppressed(bool suppressed);
    void revealCloseInCorner();
    void placeOverlays();  // 摆名字、✕、缩放把手的位置。子类内容区的布局变了也可以调
    // 名字标签本身：子类要自己控制它的显示效果时用(视频播放器让它跟控制栏一起淡入淡出)
    QLabel *titleLabel() const { return m_title; }

public:
    // 「添加到波形」选目标时用：控件中间显示一个大编号(text 空 = 不显示)，highlighted 时边框换成强调色
    void setIdentifyBadge(const QString &text, bool highlighted);

    // 数据中心删掉 / 在中间插入了一个(function 的)通道，后面的通道编号挪了一位。
    // 记着通道编号的控件要跟着改，不然会显示别的通道。工作台统一通知所有页面的控件
    virtual void channelRemoved(int) {}
    virtual void channelInserted(int) {}

    // 代替用户操作控件(AI 助手用)：效果跟用户在界面上操作完全一样，按控件自己的设置发命令。
    //   滑条 / 旋钮：value 是数值，设成它并发送；按钮：按一下(value 不用)；
    //   开关：value 是 true / false；下拉选择：value 是选项文字或序号(从 0 开始)。
    // 不支持操作、还没设置命令、值不对时返回 false，error 写原因(不弹设置窗口)
    virtual bool operate(const QJsonValue &value, QString *error);

    // 编号跟着挪的小工具：删了 removed 号后 channel 变成几；channel 正好是被删的那个时返回 ifRemoved
    static int afterRemoval(int channel, int removed, int ifRemoved)
    {
        return channel > removed ? channel - 1 : channel == removed ? ifRemoved : channel;
    }
    static int afterInsertion(int channel, int at) { return channel >= at ? channel + 1 : channel; }

protected:
    // 读数值时最新的多少帧不算：实时是 0；暂停、往回翻看时跟示波器停在同一刻(TimeWindow::displayLag)。
    // 读最新值的控件用 ChannelStore::displayValue(通道, displayLag()) 代替 latestValue
    qsizetype displayLag() const;
    bool isTimeFrozen() const;  // 示波器暂停了(或正滑回最新)：动画类控件(粒子)跟着停

    // 右键菜单最上面放子类自己的操作(比如波形的「通道」「频域」)，下面基类再接「设置… / 改名… / 关闭」
    virtual void fillContextMenu(QMenu *) {}

    virtual QJsonObject saveSettings() const { return {}; }
    virtual void loadSettings(const QJsonObject &) {}
    virtual void openSettings() {}

    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    // 鼠标进来显示 ✕ 和缩放把手，出去藏起来。子类重写时记得调用 Tile 的版本
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void setChromeVisible(bool visible);  // 鼠标进来 / 出去：鼠标移上来才显示的东西淡入 / 淡出
    // 名字、✕、缩放把手、编号改成原生视图：内容是原生视图(网页)时，它们才能叠在内容上面而不是被盖住
    void makeChromeNative();
    // 原生视图的名称、按钮怎么设透明度(淡入淡出)：基类不知道平台，子类(内容是原生视图的控件)自己去设。
    // 返回 false = 做不到，基类就让它们直接出现 / 消失
    virtual bool setNativeChromeOpacity(QWidget *, double) { return false; }

private:
    void rename();
    void startChromeFade();
    void applyChromeOpacity(double opacity);
    void addDisplayMenu(QMenu *menu);

    const TimeWindow *m_timeWindow = nullptr;
    QString m_name;   // 控件名，存进布局；标签上显示的不一定是它(见 titleText)
    QLabel *m_title;  // 浮在角上的名字标签
    QToolButton *m_close;
    bool m_cornerClose = false;
    bool m_inCloseCorner = false;
    void updateCloseCorner(const QPoint &pos);
    QVBoxLayout *m_layout;
    QWidget *m_grip;
    QLabel *m_badge;  // 选目标时中间的大编号，平时藏着
    QRect m_gridRect;
    bool m_hasSettings = false;
    bool m_layoutLocked = false;
    bool m_floating = false;
    bool m_relocating = false;
    bool m_hovered = false;
    bool m_pointerInside = false;  // 鼠标在这个控件里(含子控件)：缩放把手跟着它走，不等「停住才显示」
    bool m_titleSuppressed = false;
    bool m_nativeChrome = false;
    double m_aspectLock = 0.0;
    ChromeMode m_titleMode = ChromeMode::Always;
    bool m_titleModeSet = false;  // 用户改过(没改过用 defaultTitleMode)
    ChromeMode m_controlsMode = ChromeMode::Hover;
    bool m_chromeIdle = false;
    double m_chromeOpacity = 0.0;
    QVariantAnimation *m_chromeFade = nullptr;
    // 鼠标停在顶上多久才显示名字、✕(setChromeRevealDelay)：0 = 一移进来就显示
    int m_chromeRevealDelay = 0;
    QTimer *m_chromeHoverPoll = nullptr;    // 鼠标在控件上时每 60 毫秒看一次位置
    QTimer *m_chromeRevealTimer = nullptr;  // 停在顶上那一条够不够久
    QPoint m_chromeHoverAnchor;             // 上一回记下的位置：动了就重新计时(要停住不动才显示)
    QGraphicsOpacityEffect *m_titleEffect = nullptr;
    QGraphicsOpacityEffect *m_closeEffect = nullptr;
    QGraphicsOpacityEffect *m_gripEffect = nullptr;
    // 拖动把手(setDragHandle)：按下的位置、是不是已经开始拖了
    QWidget *m_dragHandle = nullptr;
    QPoint m_handlePress;  // 屏幕坐标
    bool m_handlePressed = false;
    bool m_handleDragging = false;
    bool titleVisible() const;
};

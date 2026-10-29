#pragma once

#include <QFrame>
#include <QJsonObject>
#include <QRect>
#include <QSize>

class QLabel;
class QMenu;
class QToolButton;
class QVBoxLayout;

// 工作台里的一块控件：内容占满整块，没有单独的标题栏。
// 名字是一块小标签，浮在内容的一个角上(在哪个角由子类决定)，按住它拖动、双击改名；
// ✕ 和右下角的缩放把手鼠标移上来才出现。控件自己的操作(波形的通道、频域，各种设置)都在右键菜单里。
// 波形、按钮、数值显示都继承它，以后的滑条、仪表盘也一样。
// 页面(TileCanvas)只认 Tile，不关心具体是哪一种：用虚函数问它类型名、默认尺寸、怎么存取设置
class Tile : public QFrame
{
    Q_OBJECT

public:
    explicit Tile(const QString &title, QWidget *parent = nullptr);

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

    // 鼠标位置(控件自己的坐标)是不是在名字标签上或者四周的边上：页面靠它判断"按住这里可以拖动"
    bool isInHeader(const QPoint &pos) const;
    QWidget *resizeGrip() const { return m_grip; }

    // 保存 / 恢复布局：基类负责类型、标题、位置，子类只管自己的设置(saveSettings / loadSettings)
    QJsonObject toJson() const;
    void loadJson(const QJsonObject &json);

signals:
    void closeRequested(Tile *tile);
    void minimumGridSizeChanged();                  // 最小尺寸变了(比如波形打开了频谱)，页面会试着把控件拉大
    void commandRequested(const QByteArray &data);  // 按钮这类控件要发命令给设备

protected:
    // protected：只有子类能调用，外面用不到
    void enableSettings();  // 右键菜单里加一项「设置…」，点了调用 openSettings()
    void setContent(QWidget *content);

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

    // 名字标签放在哪：返回标签左上角在控件里的坐标。默认是内容的左上角，子类可以换个不挡东西的地方
    virtual QPoint titlePosition(const QSize &titleSize) const;
    // false：名字平时不显示，鼠标移上来才出现(按钮上本来就写着字，名字再常驻就重复了)
    virtual bool isTitleAlwaysShown() const { return true; }
    // 名字标签的大小变了(改名了)。波形图靠它把左上角的提示往右让
    virtual void titleSizeChanged(const QSize &) {}
    QSize titleSize() const;
    // 暂时藏起名字(波形图：鼠标在图上时藏起来，方便看波形)。藏起来时也不能按住名字拖动
    void setTitleSuppressed(bool suppressed);
    void placeOverlays();  // 摆名字、✕、缩放把手的位置。子类内容区的布局变了也可以调

    // 右键菜单最上面放子类自己的操作(比如波形的「通道」「频域」)，下面基类再接「设置… / 改名… / 关闭」
    virtual void fillContextMenu(QMenu *) {}

    virtual QJsonObject saveSettings() const { return {}; }
    virtual void loadSettings(const QJsonObject &) {}
    virtual void openSettings() {}

    void resizeEvent(QResizeEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    // 鼠标进来显示 ✕ 和缩放把手，出去藏起来。子类重写时记得调用 Tile 的版本
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setChromeVisible(bool visible);  // ✕ 和缩放把手(名字不常驻时连名字)一起显示 / 隐藏
    void rename();

    QString m_name;   // 控件名，存进布局；标签上显示的不一定是它(见 titleText)
    QLabel *m_title;  // 浮在角上的名字标签
    QToolButton *m_close;
    QVBoxLayout *m_layout;
    QWidget *m_grip;
    QRect m_gridRect;
    bool m_hasSettings = false;
    bool m_hovered = false;
    bool m_titleSuppressed = false;
};

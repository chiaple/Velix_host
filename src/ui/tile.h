#pragma once

#include <QFrame>
#include <QJsonObject>
#include <QRect>
#include <QSize>

class QHBoxLayout;
class QLabel;
class QVBoxLayout;

// 工作台里的一块控件：内容占满整块；标题栏(标题 + 子类自己的按钮 + 关闭)和右下角的缩放把手
// 平时藏起来，鼠标移到控件上时才浮出来，盖在内容的最上面，不占内容的地方。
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
    virtual QSize minimumGridSize() const { return {2, 2}; }

    // 在页面网格里占的格子，由页面负责摆放
    QRect gridRect() const { return m_gridRect; }
    void setGridRect(const QRect &cells) { m_gridRect = cells; }

    // 鼠标位置(控件自己的坐标)是不是在标题栏上：页面靠它判断"按住这里可以拖动"。标题栏藏起来时总是 false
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
    void addHeaderWidget(QWidget *widget);  // 放在标题栏右侧、关闭按钮左边
    void addSettingsButton();               // 加一个 ⚙，点了调用 openSettings()
    void setContent(QWidget *content);

    virtual QJsonObject saveSettings() const { return {}; }
    virtual void loadSettings(const QJsonObject &) {}
    virtual void openSettings() {}

    void resizeEvent(QResizeEvent *event) override;
    // 鼠标进来显示标题栏和缩放把手，出去藏起来。子类重写时记得调用 Tile 的版本
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setChromeVisible(bool visible);  // 标题栏和缩放把手一起显示 / 隐藏

    QWidget *m_headerBar;  // 标题栏：不放进布局，自己摆在最上面，盖住内容
    QLabel *m_title;
    QHBoxLayout *m_header;
    QVBoxLayout *m_layout;
    QWidget *m_grip;
    QRect m_gridRect;
};

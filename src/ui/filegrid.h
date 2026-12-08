#pragma once

#include <QPointer>
#include <QWidget>

class QToolButton;

// 文件区的方格视图：一个文件一张小卡片，缩略图在上、名字在下。
// 视频、图片用文件控件同一套缩略图(ThumbnailCache)，别的文件画类型图标和扩展名
class FileTile : public QWidget
{
    Q_OBJECT

public:
    FileTile(const QString &name, const QString &path, const QString &remote, QWidget *parent = nullptr);

    void setFavorite(bool on);
    void setMissing(bool on);    // 本机文件找不到了：卡片淡一点(没保存的在线文件不算)
    void setSelected(bool on);   // 多选时选中
    void setWarning(bool on);    // 云端已删除、本机改过：名字标红
    // 正在保存到本机：缩略图底部画进度条，下面写「4% · 15 MB / 352 MB · 2.3 MB/s」。fraction < 0 是不知道总大小
    void setProgress(double fraction, const QString &text);
    // 右上角的按钮(保存到本机的云 / 绿色勾 / 上传回云端)：卡片管位置
    void setCornerButton(QToolButton *button);

    static int heightFor(int width);  // 卡片宽 → 高

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QString m_name;
    QString m_path;
    QString m_remote;
    QString m_key;  // 缩略图编号
    bool m_favorite = false;
    bool m_missing = false;
    bool m_selected = false;
    bool m_warning = false;
    bool m_hover = false;
    bool m_saving = false;
    double m_fraction = -1;
    QString m_progressText;
    QPointer<QToolButton> m_corner;
};

// 一组卡片：按宽度排成几列(侧边栏窄时 2 列，拉宽了自动多几列)，高度跟着行数走
class FileGrid : public QWidget
{
    Q_OBJECT

public:
    explicit FileGrid(QWidget *parent = nullptr);
    void addTile(FileTile *tile);
    int columnsFor(int width) const;

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    static constexpr int kMinTileWidth = 96;
    static constexpr int kGap = 6;

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void layoutTiles();
    QList<FileTile *> m_tiles;
};

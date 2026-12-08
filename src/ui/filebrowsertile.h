#pragma once

#include "ui/tile.h"

class ElidedLabel;
class FileStore;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QTimer;
class QToolButton;

// 文件管理器：在工作台上浏览文件区(跟侧边栏「文件」同一份)。
// 方格视图显示缩略图(图片、视频的画面)，列表视图一行一个，带大小 / 在线 / 缺失；
// 双击文件夹进去，双击视频交给视频播放器控件播放，图片和其他文件用系统默认程序打开。
// 右键可以收藏 / 取消收藏(跟文件区的星标同一个)；可以只看收藏的、按名字搜索(搜索时不分文件夹)
class FileBrowserTile : public Tile
{
    Q_OBJECT

public:
    enum class View { Grid, List };

    FileBrowserTile(const QString &title, FileStore *files, QWidget *parent = nullptr);
    QString typeName() const override { return QStringLiteral("filebrowser"); }
    QSize defaultGridSize() const override { return {96, 72}; }
    QSize minimumGridSize() const override { return {40, 30}; }
    // 名称标签会压住上面一行(上一级、位置)：不显示，按住位置那一行拖动控件
    ChromeMode defaultTitleMode() const override { return ChromeMode::Never; }
    bool isInHeader(const QPoint &pos) const override;

    View view() const { return m_view; }
    void setView(View view);
    QString folder() const { return m_folder; }
    void openFolder(const QString &folder);
    // 底下那一行显示一句提示(几秒后恢复成「N 个项目」)
    void showMessage(const QString &text, bool error = false);

    // 列表里的一项：文件夹(编号是空的)或文件
    static constexpr int kIdRole = Qt::UserRole;
    static constexpr int kFolderRole = Qt::UserRole + 1;   // 文件夹路径(文件夹项)
    static constexpr int kMetaRole = Qt::UserRole + 2;     // 大小 / 在线 / 缺失 / 几个项目
    static constexpr int kFavoriteRole = Qt::UserRole + 3;
    static constexpr int kPathRole = Qt::UserRole + 4;
    static constexpr int kRemoteRole = Qt::UserRole + 5;
    static constexpr int kMissingRole = Qt::UserRole + 6;
    // 在线文件的状态：0 不是在线文件，1 没保存到本机(云)，2 已保存(绿色勾)，3 云端已删除、本机改过(上传)
    static constexpr int kSaveRole = Qt::UserRole + 7;
    enum Save { NotOnline = 0, Unsaved = 1, Saved = 2, RemoteGone = 3 };
    // 正在保存到本机：进度(0~1，不知道总大小是 -1)；没在保存时没有这一项
    static constexpr int kProgressRole = Qt::UserRole + 8;

signals:
    // 双击视频(或右键「播放」)：工作台交给视频播放器控件
    void playRequested(const QString &fileId);
    // 进了一个文件夹(在线文件夹要实时读一下)：工作台转给主窗口，文件区去读
    void folderOpened(const QString &folder);
    // 在线文件：保存到本机 / 释放本机副本 / 上传回云端(下载、上传归文件区管，工作台转给它)
    void saveRequested(const QString &fileId);
    void releaseRequested(const QString &fileId);
    void uploadBackRequested(const QString &fileId);

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void refresh();
    void applyView();
    void activate(QListWidgetItem *item);
    void showItemMenu(const QPoint &pos);
    void updateStatus();
    void setThumbSize(int size);
    void updateFavoritesIcon();
    void saveAction(const QString &id, int state);  // 按状态发对应的请求

    FileStore *m_files;
    View m_view = View::Grid;
    QString m_folder;            // 当前文件夹；空的是最上层
    bool m_favoritesOnly = false;
    int m_thumbSize = 132;       // 方格视图里一格的宽度(Ctrl + 滚轮调)

    QToolButton *m_up;
    ElidedLabel *m_path;
    QLineEdit *m_search;
    QToolButton *m_favorites;
    QToolButton *m_grid;
    QToolButton *m_list;
    QListWidget *m_items;
    QLabel *m_status;
    QString m_message;
    bool m_messageError = false;
    QTimer *m_messageTimer;
};

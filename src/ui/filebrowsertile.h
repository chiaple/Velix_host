#pragma once

#include "ui/filebrowserdelegate.h"
#include "ui/tile.h"

class Breadcrumb;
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
    using View = FileBrowserDelegate::View;
    using Save = FileBrowserDelegate::Save;
    static constexpr Save NotOnline = Save::NotOnline;
    static constexpr Save Unsaved = Save::Unsaved;
    static constexpr Save Saved = Save::Saved;
    static constexpr Save RemoteGone = Save::RemoteGone;
    static constexpr Save Modified = Save::Modified;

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
    static constexpr int kIdRole = FileBrowserDelegate::kIdRole;
    static constexpr int kFolderRole = FileBrowserDelegate::kFolderRole;
    static constexpr int kMetaRole = FileBrowserDelegate::kMetaRole;
    static constexpr int kFavoriteRole = FileBrowserDelegate::kFavoriteRole;
    static constexpr int kPathRole = FileBrowserDelegate::kPathRole;
    static constexpr int kRemoteRole = FileBrowserDelegate::kRemoteRole;
    static constexpr int kMissingRole = FileBrowserDelegate::kMissingRole;
    static constexpr int kSaveRole = FileBrowserDelegate::kSaveRole;
    static constexpr int kProgressRole = FileBrowserDelegate::kProgressRole;
    static constexpr int kTagsRole = FileBrowserDelegate::kTagsRole;

signals:
    // 双击视频(或右键「播放」)：工作台交给视频播放器控件
    void playRequested(const QString &fileId);
    // 进了一个文件夹(在线文件夹要实时读一下)：工作台转给主窗口，文件区去读
    void folderOpened(const QString &folder);
    // 在线文件：保存到本机 / 释放本机副本 / 上传回云端(下载、上传归文件区管，工作台转给它)
    void saveRequested(const QString &fileId);
    void releaseRequested(const QString &fileId);
    void uploadBackRequested(const QString &fileId);
    // 右下角「校验文件…」「批量校验文件夹…」：工作台转给主窗口的校验计算器
    void checksumFilesRequested(const QStringList &fileIds);
    void checksumFolderRequested(const QString &folder);
    // 顶上那两个按钮(跟侧边栏文件区一样)：添加电脑上的文件 / 文件夹、在线位置。
    // 对话框和实际的文件区操作归文件区管，控件只把「加什么、加到哪个文件夹」发出去
    void addFilesRequested(const QString &folder);
    void addFolderRequested(const QString &folder);
    void linkFolderRequested(const QString &parent);
    void remoteRequested(const QString &folder);

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    void scheduleRefresh();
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
    Breadcrumb *m_path;
    QLineEdit *m_search;
    QToolButton *m_favorites;
    QToolButton *m_grid;
    QToolButton *m_list;
    QToolButton *m_add = nullptr;     // 添加文件 / 文件夹(带菜单)
    QToolButton *m_remote = nullptr;  // 在线位置
    QListWidget *m_items;
    QHash<QString, QListWidgetItem *> m_fileItems;
    QLabel *m_status;
    QString m_message;
    bool m_messageError = false;
    QTimer *m_messageTimer;
    QTimer *m_refreshCooldown = nullptr;
    bool m_dirty = false;
};

#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class FileStore;

// 用户目录（「设置」→「常规」）：统一存放本机数据与缓存，方便迁移出系统盘或集中管理。
// 未自定义（默认）时各目录沿用系统默认位置，升级后不影响老用户的既有文件；
// 设为自定义目录后，以下目录统一归到 <用户目录> 下：
//   remote-cache/       在线文件本机缓存
//   thumbnails/         文件区缩略图磁盘缓存
//   captures/           示波器单次触发自动导出的 CSV
//   ai/conversations/   AI 助手对话记录
//   ai/downloads/       AI 工具下载的文件
//   ai/workspace/       AI 工具默认工作目录
//   logs/               日志默认目录（未在「设置 → 日志」单独指定文件夹时生效）
// 录制 .vxrec、导出 CSV / 配置的默认保存位置也指向用户目录。
// 布局配置 workspace.json 与插件仍保留在系统配置目录，避免更换目录时丢失布局和插件。
namespace UserDirectory {

struct Paths
{
    QString remoteCache;
    QString thumbnails;
    QString captures;
    QString aiConversations;
    QString aiDownloads;
    QString aiWorkspace;
    QString defaultLogs;
    QString defaultExports;
};

struct MigrationResult
{
    int filesMoved = 0;
    int remoteEntriesUpdated = 0;
    QStringList errors;
    bool ok() const { return errors.isEmpty(); }
};

// 已设置的自定义用户目录（空字符串表示使用系统默认位置）
QString path();
bool isCustom();
void setPath(const QString &dir);

// 检查目录是否可创建且可写；空字符串（恢复默认）视为有效
bool canUseDirectory(const QString &dir, QString *error = nullptr);

// baseDir 为空时返回各系统默认位置，非空时返回 <baseDir> 下的对应子目录
Paths pathsFor(const QString &baseDir);
Paths currentPaths();

QString remoteCacheDir();
QString thumbnailsDir();
QString capturesDir();
QString aiConversationsDir();
QString aiDownloadsDir();
QString aiWorkspaceDir();
QString defaultLogsDir();
QString defaultExportsDir();

// 将旧用户目录下的缓存与数据迁移到新目录，并同步更新文件区中的在线文件缓存路径。
// includeLogs 为 true 时同时迁移日志目录（迁移前调用 beforeMoveLogs 以便关闭已打开的日志文件）。
MigrationResult migrate(const QString &oldBase, const QString &newBase, FileStore *files = nullptr,
                        bool includeLogs = false, const std::function<void()> &beforeMoveLogs = {});

class Notifier : public QObject
{
    Q_OBJECT
signals:
    void changed();
};
Notifier *notifier();

}  // namespace UserDirectory

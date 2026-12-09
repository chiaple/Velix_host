#pragma once

#include <QComboBox>
#include <QJsonObject>
#include <QWidget>

class QCheckBox;
class FileStore;
namespace Automation {
struct Step;
}

// 统一的文件夹选择(#13)：文件区的所有文件夹(在线文件夹带云图标、关联本机目录的带链接图标，提示真实路径)，
// 后面跟着 ${变量}；可以手写。folder() 去掉首尾空白和末尾的 "/"
class FolderCombo : public QComboBox
{
    Q_OBJECT

public:
    FolderCombo(const FileStore *files, const QStringList &variableNames, QWidget *parent = nullptr);
    QString folder() const;
    void setFolder(const QString &folder);
};

// 文件查找范围(#13)：传输文件、计算校验、文件操作共用。
// 「仅在指定文件夹中查找」+ 文件夹 + 包含子文件夹 + 匹配到多个时取最新 + 使用前刷新 + 自动下载在线文件
class FileScopeEditor : public QWidget
{
    Q_OBJECT

public:
    FileScopeEditor(const FileStore *files, const QStringList &variableNames, QWidget *parent = nullptr);
    void setStep(const Automation::Step &step);
    // 写进步骤 JSON(folder / subfolders / pick / refresh / download)，先去掉旧的
    void writeJson(QJsonObject &json) const;
    bool scoped() const;

signals:
    void changed();

private:
    void updateEnabled();

    QCheckBox *m_scoped;
    FolderCombo *m_folder;
    QCheckBox *m_subfolders;
    QCheckBox *m_newest;
    QCheckBox *m_refresh;
    QCheckBox *m_download;
};

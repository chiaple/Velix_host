#pragma once

#include <QComboBox>
#include <QHash>
#include <QMenu>
#include <QStringList>
#include <functional>

#include "automation/flow.h"
#include "automation/variables.h"

class FileStore;
class QLineEdit;

struct VariableChoiceSource
{
    QString flowId;
    QString title;
    Automation::VariableInput input;
};

QList<VariableChoiceSource> variableChoiceSources(const QString &name, const QList<Automation::Flow> &flows,
                                                  const Automation::VariableInput &legacy,
                                                  const Automation::Flow *draft = nullptr);
void showVariableChoices(QLineEdit *edit, const QList<VariableChoiceSource> &sources,
                         const Automation::Variables &values, const FileStore *files,
                         const std::function<void(const QString &)> &pick);

// 文件区路径按层级展开；仅传入的路径可选，筛选后缺少的祖先只用于导航。
class FolderMenu : public QMenu
{
    Q_OBJECT

public:
    using QMenu::QMenu;
    void addFolders(const QStringList &paths, const QHash<QString, QString> &labels = {}, const QString &current = {});

signals:
    void folderPicked(const QString &path);

protected:
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool pickFolderAction(const QAction *action);
};

// 变量可选值来自「文件区的文件夹」时用的下拉框：点开是一层层的菜单——先列一级文件夹，
// 鼠标停在有子文件夹的那一项上才展开下一层；直接点带子文件夹的那一项 = 选这个文件夹本身，
// 不用再进子菜单点一次。这样不用把整个文件夹树平铺成一大串。
class FolderComboBox : public QComboBox
{
    Q_OBJECT

public:
    explicit FolderComboBox(QWidget *parent = nullptr);

    // 可选值就是文件区的文件夹列表(深度优先的顺序，父后面紧跟子)
    void setFolders(const QStringList &folders) { m_folders = folders; }

signals:
    void folderPicked(const QString &path);

protected:
    void showPopup() override;

private:
    void pick(const QString &path);
    QStringList m_folders;
};

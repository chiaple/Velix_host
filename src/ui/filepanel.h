#pragma once

#include <QSet>
#include <QWidget>

class QLabel;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;
class FileStore;

// 文件区(侧边栏的「文件」标签)：要发给设备的文件(固件、配置……)存在这里，
// 命令行的「发送文件」、流程的「传输文件」步骤都从这里选。
//
//   [＋ 添加文件] [＋ 文件夹]
//   [搜索名字、标签、文件夹……]
//   ▾ 主控 Flash  2                     ⋯   ← 文件夹，点一下折叠 / 展开；⋯ 里添加文件、改名、删除
//   固件  [YMODEM]                [发送] ⚙ ✕
//   app.bin · 48.0 KB · CRC32 1A2B3C4D
//   [0x1234]                                ← 标签
//
// 文件夹是软件里的分类(不会在电脑上建文件夹)，只有一层，没放进文件夹的在「未分类」；
// 一个文件夹都没有时不显示分组。
// 搜索时只显示对得上的文件，所有文件夹都展开。
//
// 只记路径：文件重新编译、覆盖之后，这里的大小、时间、CRC 跟着变(切到这个标签时重新读)，
// 发送时也是读最新的。跟 CommandPanel 一样只管显示和编辑，真正发送由主窗口接 sendRequested 去做
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    explicit FilePanel(FileStore *store, QWidget *parent = nullptr);

    // 先选文件，再起名字、选传输方式。命令行的「添加文件…」也调它。folder：放进哪个文件夹(空的是未分类)
    void addFile(const QString &folder = QString());

signals:
    void sendRequested(const QString &fileId);

protected:
    void showEvent(QShowEvent *event) override;  // 切到这个标签时重新读文件信息

private:
    void rebuild();
    QWidget *createRow(int index);
    QWidget *createFolderHeader(const QString &folder, int count);
    // id 为空表示新建；folder 是新建时默认放进的文件夹
    void edit(const QString &id, const QString &newPath = QString(), const QString &folder = QString());
    void newFolder();
    void renameFolder(const QString &folder);
    void removeFolder(const QString &folder);
    void remove(const QString &id);

    FileStore *m_store;
    QVBoxLayout *m_rows;
    QScrollArea *m_scroll;
    QLabel *m_hint;
    QLineEdit *m_search;
    QLabel *m_noMatch;               // 搜不到时的提示
    QSet<QString> m_collapsed;       // 折叠起来的文件夹(记在 QSettings 里，下次打开还是折叠的)
};

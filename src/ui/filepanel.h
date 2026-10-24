#pragma once

#include <QWidget>

class QLabel;
class QScrollArea;
class QVBoxLayout;
class FileStore;

// 文件区(侧边栏的「文件」标签)：要发给设备的文件(固件、配置……)存在这里，
// 命令行的「发送文件」、流程的「传输文件」步骤都从这里选。
//
//   固件  [YMODEM]                [发送] ⚙ ✕
//   app.bin · 48.0 KB · CRC32 1A2B3C4D
//
// 只记路径：文件重新编译、覆盖之后，这里的大小、时间、CRC 跟着变(切到这个标签时重新读)，
// 发送时也是读最新的。跟 CommandPanel 一样只管显示和编辑，真正发送由主窗口接 sendRequested 去做
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    explicit FilePanel(FileStore *store, QWidget *parent = nullptr);

    void addFile();  // 先选文件，再起名字、选传输方式。命令行的「添加文件…」也调它

signals:
    void sendRequested(const QString &fileId);

protected:
    void showEvent(QShowEvent *event) override;  // 切到这个标签时重新读文件信息

private:
    void rebuild();
    QWidget *createRow(int index);
    void edit(const QString &id, const QString &newPath = QString());  // id 为空表示新建
    void remove(const QString &id);

    FileStore *m_store;
    QVBoxLayout *m_rows;
    QScrollArea *m_scroll;
    QLabel *m_hint;
};

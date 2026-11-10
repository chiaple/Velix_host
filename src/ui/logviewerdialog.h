#pragma once

#include <QDialog>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

// 在软件里直接看日志(「设置」→「日志」→「查看日志…」、「自动化」→「管理」→「查看流程报告…」)：
//   左边按「收发记录 / 流程报告 / 运行日志」分组列出日志文件，最新的在前
//   右边是文件内容：时间、收发箭头、自动化日志、提示、警告 / 出错、成功 / 失败按配色表着色；
//   搜索(回车找下一个、Shift+回车找上一个)、刷新、自动刷新(盯着正在写的文件)、在文件夹中显示。
// 文件太大(收发记录一个能到 50 MB)只显示最后 4 MB。不挡主窗口，同一时间只开一个
class LogViewerDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Kind { Traffic, FlowReports, AppLog };
    // 打开(已经开着就拿到前面来)，选中这一类里最新的文件
    static void open(QWidget *parent, Kind kind);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;  // 搜索框里 Shift+回车

private:
    explicit LogViewerDialog(QWidget *parent);
    void rebuildList(Kind select);
    void showFile(const QString &path);
    void reload(bool keepPosition);
    void find(bool backward);

    QTreeWidget *m_list;
    QPlainTextEdit *m_text;
    QLineEdit *m_search;
    QCheckBox *m_autoRefresh;
    QLabel *m_info;      // 文件路径、大小
    QTimer *m_timer;     // 自动刷新：每秒看一次文件变没变
    QString m_path;      // 正在看的文件
    qint64 m_shownSize = -1;
    Kind m_kind = Kind::AppLog;  // 打开时要看的那一类(刷新时保持展开)
};

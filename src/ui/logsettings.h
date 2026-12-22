#pragma once

#include <QObject>
#include <QString>

// 日志的设置(「设置」→「日志」)，整个程序一份，存在设置里：
//   <日志文件夹>/收发记录/  命令行里的收发、自动化日志、提示，按天分文件。默认不记，打开才记
//   <日志文件夹>/流程报告/  每次流程跑完一份报告。默认记
//   <日志文件夹>/运行日志/  软件自己的诊断记录(启动、连接、出错……)，一直记，只留最近 7 天
// 日志文件夹默认是「文稿 / Documents」里的 Velix/logs
namespace LogSettings {

QString defaultFolder();
QString folder();
bool isCustomFolder();
void setFolder(const QString &folder);

bool saveTraffic();
void setSaveTraffic(bool on);
bool saveFlowReports();
void setSaveFlowReports(bool on);

QString trafficFolder();     // <日志文件夹>/收发记录
QString flowReportFolder();  // <日志文件夹>/流程报告
QString appLogFolder();      // <日志文件夹>/运行日志
QString recordFolder();      // <日志文件夹>/测试记录：流程「记录到表格」写的 CSV 不是完整路径时放这里

constexpr int kAppLogKeepDays = 7;
constexpr qint64 kMaxFileBytes = 50LL * 1024 * 1024;  // 一个日志文件最大 50 MB，超过另起一个

// 设置改了发 changed：主窗口接上它换文件夹
class Notifier : public QObject
{
    Q_OBJECT
signals:
    void changed();
};
Notifier *notifier();

}  // namespace LogSettings

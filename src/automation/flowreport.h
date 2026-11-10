#pragma once

#include <QDateTime>
#include <QList>
#include <QString>

namespace Automation {

// 一次流程运行的报告：开始时间、结束时间、用时、结果，加上运行中每一行日志(带时间)。
// 流程跑完存成一个文本文件，产线追溯「哪块板子什么时候烧了什么、结果怎样」用。
// 纯数据和文字，不碰文件和界面，方便测试；存文件由主窗口做
class FlowReport
{
public:
    void start(const QString &flowName, const QString &profile, const QDateTime &when);
    void addLine(const QString &text, const QDateTime &when);
    void finish(bool success, const QString &resultText, const QString &message, const QDateTime &when);

    bool isStarted() const { return m_started.isValid(); }
    bool isFinished() const { return m_finished.isValid(); }

    // 报告全文(UTF-8 文本)
    QString text() const;
    // 建议的文件名：「2026-11-10_120000_固件更新_成功.txt」，流程名里文件名不能用的字符换成 _
    QString fileName() const;

private:
    struct Line
    {
        QDateTime when;
        QString text;
    };
    QString m_flowName;
    QString m_profile;
    QDateTime m_started;
    QDateTime m_finished;
    bool m_success = false;
    QString m_resultText;
    QString m_message;
    QList<Line> m_lines;
};

} // namespace Automation

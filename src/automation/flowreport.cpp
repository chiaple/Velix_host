#include "automation/flowreport.h"

#include <QObject>
#include <QRegularExpression>

namespace Automation {

void FlowReport::start(const QString &flowName, const QString &profile, const QDateTime &when)
{
    *this = FlowReport();
    m_flowName = flowName;
    m_profile = profile;
    m_started = when;
}

void FlowReport::addLine(const QString &text, const QDateTime &when)
{
    if (isStarted() && !isFinished())
        m_lines.append({when, text});
}

void FlowReport::finish(bool success, const QString &resultText, const QString &message, const QDateTime &when)
{
    if (!isStarted() || isFinished())
        return;
    m_finished = when;
    m_success = success;
    m_resultText = resultText;
    m_message = message;
}

QString FlowReport::text() const
{
    const QString format = QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz");
    QStringList out;
    out << QObject::tr("流程：%1").arg(m_flowName);
    if (!m_profile.isEmpty())
        out << QObject::tr("方案：%1").arg(m_profile);
    out << QObject::tr("开始：%1").arg(m_started.toString(format));
    if (isFinished()) {
        out << QObject::tr("结束：%1").arg(m_finished.toString(format));
        out << QObject::tr("用时：%1 秒").arg(QString::number(m_started.msecsTo(m_finished) / 1000.0, 'f', 3));
        out << (m_message.isEmpty() ? QObject::tr("结果：%1").arg(m_resultText)
                                    : QObject::tr("结果：%1(%2)").arg(m_resultText, m_message));
    } else {
        out << QObject::tr("结果：没跑完");
    }
    out << QString() << QObject::tr("运行记录：");
    for (const Line &line : m_lines)
        out << QStringLiteral("%1  %2").arg(line.when.toString(format), line.text);
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString FlowReport::fileName() const
{
    // Windows 文件名里不能有 \ / : * ? " < > |，还有控制字符
    QString name = m_flowName.trimmed();
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")), QStringLiteral("_"));
    if (name.isEmpty())
        name = QObject::tr("流程");
    const QString result = !isFinished() ? QObject::tr("没跑完") : m_success ? QObject::tr("成功") : QObject::tr("失败");
    return QStringLiteral("%1_%2_%3.txt")
        .arg(m_started.toString(QStringLiteral("yyyy-MM-dd_HHmmss")), name, result);
}

} // namespace Automation

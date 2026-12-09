// 流程「Modbus 读写」步骤(#15 阶段 3)：发一行 Modbus 命令，等 Modbus 连接回结果再往下走。
// 连接做完每条命令都会发一行(ModbusSource::writeResult)：
//   MODBUS OK 目标 值 / MODBUS READ 目标 值… / MODBUS RAW 应答十六进制 / MODBUS FAIL 目标 原因
// 连接按顺序做命令，流程同时只等一条，所以等到的第一行 MODBUS 结果就是这一步的
#include "automation/flowrunner.h"

#include <QRegularExpression>
#include <QTimer>

namespace Automation {

void FlowRunner::startModbus(const Step &step)
{
    const QString request = expand(step.modbusRequest).simplified();
    static const QRegularExpression unfilled(QStringLiteral("\\$\\{[^}]*\\}"));
    if (request.isEmpty() || unfilled.match(request).hasMatch()) {
        finishFrame(Result::Failed, tr("Modbus 命令中有未赋值的变量：%1").arg(request));
        return;
    }
    m_waitStep = &step;
    m_lastSent = request.toUtf8() + '\n';
    m_lastSentShown = request;
    m_waiting = Waiting::Modbus;  // 先标成在等再发：命令写错时连接当场就回 FAIL
    m_waitClock.start();
    m_waitLimitMs = step.timeoutMs;
    m_timer->start(step.timeoutMs);
    emit logMessage(tr("Modbus：%1").arg(request));
    emit sendRequested(m_lastSent, m_lastSentShown);
}

bool FlowRunner::modbusResult(const QString &line)
{
    if (m_waiting != Waiting::Modbus || !line.startsWith(QLatin1String("MODBUS ")))
        return false;
    const Step &step = *m_waitStep;
    m_timer->stop();
    m_waiting = Waiting::None;
    m_lastLine = line;  // 后面的「判断」可以拿它比
    const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QString kind = parts.value(1);
    if (kind == QLatin1String("FAIL")) {
        const QString reason = parts.mid(2).join(QLatin1Char(' '));
        if (step.continueOnFail) {
            emit logMessage(tr("Modbus 失败(%1)，按配置继续往下").arg(reason), QStringLiteral("warning"));
            if (!step.saveAs.isEmpty())
                assign(step.saveAs, QString());
        } else {
            finishFrame(Result::Failed, tr("Modbus 失败：%1").arg(reason));
        }
        return true;
    }
    QString value;
    if (kind == QLatin1String("READ"))
        value = parts.mid(3).join(QLatin1Char(' '));  // READ 目标 值…
    else if (kind == QLatin1String("RAW"))
        value = parts.mid(2).join(QLatin1Char(' '));
    emit logMessage(kind == QLatin1String("READ") ? tr("Modbus 读到：%1").arg(value)
                    : kind == QLatin1String("RAW") ? tr("Modbus 应答：%1").arg(value)
                                                   : tr("Modbus 已确认：%1").arg(m_lastSentShown));
    if (!step.saveAs.isEmpty() && kind != QLatin1String("OK")) {
        assign(step.saveAs, value);
        emit logMessage(tr("变量 %1 = %2").arg(step.saveAs, value));
    }
    return true;
}

void FlowRunner::modbusTimedOut()
{
    const Step &step = *m_waitStep;
    m_waiting = Waiting::None;
    const QString message = tr("%1 ms 内未收到 Modbus 结果：%2(请确认当前连接为 Modbus)")
                                .arg(step.timeoutMs).arg(m_lastSentShown);
    if (step.continueOnFail) {
        emit logMessage(tr("%1，按配置继续往下").arg(message), QStringLiteral("warning"));
        if (!step.saveAs.isEmpty())
            assign(step.saveAs, QString());
    } else {
        finishFrame(Result::Timeout, message);
    }
}

}  // namespace Automation

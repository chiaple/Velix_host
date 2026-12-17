#include "comm/programmer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

QString hexAddress(quint32 address)
{
    return QStringLiteral("0x%1").arg(address, 8, 16, QLatin1Char('0'));
}

// 带地址的格式(.hex、.elf、.srec)不用传地址
bool hasOwnAddress(const QString &file)
{
    const QString suffix = QFileInfo(file).suffix().toLower();
    return suffix == QLatin1String("hex") || suffix == QLatin1String("elf") || suffix == QLatin1String("axf")
        || suffix == QLatin1String("srec") || suffix == QLatin1String("s19") || suffix == QLatin1String("out");
}

// 文件夹里按版本号倒序找第一个存在的(装了好几个版本时用最新的)
QString newestIn(const QString &parentGlob, const QString &relative)
{
    const QFileInfo pattern(parentGlob);
    QDir dir(pattern.path());
    QStringList folders = dir.entryList({pattern.fileName()}, QDir::Dirs, QDir::Name | QDir::Reversed);
    for (const QString &folder : folders) {
        const QString path = dir.filePath(folder + QLatin1Char('/') + relative);
        if (QFileInfo(path).isExecutable())
            return path;
    }
    return {};
}

} // namespace

QString TransferOptions::toolName(Tool tool)
{
    switch (tool) {
    case Tool::JLink: return QStringLiteral("jlink");
    case Tool::StLink: return QStringLiteral("stlink");
    case Tool::OpenOcd: return QStringLiteral("openocd");
    case Tool::Dfu: return QStringLiteral("dfu");
    case Tool::Custom: return QStringLiteral("custom");
    }
    return {};
}

bool TransferOptions::toolFromName(const QString &name, Tool *tool)
{
    for (Tool t : {Tool::JLink, Tool::StLink, Tool::OpenOcd, Tool::Dfu, Tool::Custom}) {
        if (toolName(t) == name) {
            *tool = t;
            return true;
        }
    }
    return false;
}

QString ProgrammerTransfer::findProgram(TransferOptions::Tool tool)
{
    // 图形界面启动的程序在 macOS 上拿不到终端里的 PATH：Homebrew 的位置也看一下
    const QStringList extra{QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")};
    auto inPath = [&](const QStringList &names) {
        for (const QString &name : names) {
            QString found = QStandardPaths::findExecutable(name);
            if (found.isEmpty())
                found = QStandardPaths::findExecutable(name, extra);
            if (!found.isEmpty())
                return found;
        }
        return QString();
    };
    switch (tool) {
    case TransferOptions::Tool::JLink: {
#if defined(Q_OS_WIN)
        QString found = newestIn(QStringLiteral("C:/Program Files/SEGGER/JLink*"), QStringLiteral("JLink.exe"));
        return found.isEmpty() ? inPath({QStringLiteral("JLink")}) : found;
#elif defined(Q_OS_MACOS)
        QString found = newestIn(QStringLiteral("/Applications/SEGGER/JLink*"), QStringLiteral("JLinkExe"));
        return found.isEmpty() ? inPath({QStringLiteral("JLinkExe")}) : found;
#else
        QString found = newestIn(QStringLiteral("/opt/SEGGER/JLink*"), QStringLiteral("JLinkExe"));
        return found.isEmpty() ? inPath({QStringLiteral("JLinkExe")}) : found;
#endif
    }
    case TransferOptions::Tool::StLink: {
#if defined(Q_OS_WIN)
        const QString fixed = QStringLiteral("C:/Program Files/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI.exe");
#elif defined(Q_OS_MACOS)
        const QString fixed = QStringLiteral("/Applications/STMicroelectronics/STM32Cube/STM32CubeProgrammer/"
                                             "STM32CubeProgrammer.app/Contents/MacOs/bin/STM32_Programmer_CLI");
#else
        const QString fixed = QDir::homePath() + QStringLiteral("/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI");
#endif
        if (QFileInfo(fixed).isExecutable())
            return fixed;
        return inPath({QStringLiteral("STM32_Programmer_CLI")});
    }
    case TransferOptions::Tool::OpenOcd:
        return inPath({QStringLiteral("openocd")});
    case TransferOptions::Tool::Dfu:
        return inPath({QStringLiteral("dfu-util")});
    case TransferOptions::Tool::Custom:
        return {};
    }
    return {};
}

ProgrammerTransfer::Command ProgrammerTransfer::command(const TransferOptions &o, const QString &file,
                                                        const QString &scriptPath)
{
    Command c;
    c.program = o.program.trimmed().isEmpty() ? findProgram(o.tool) : o.program.trimmed();
    const bool own = hasOwnAddress(file);
    const QString address = hexAddress(o.address);
    const QString interfaceName = o.interfaceName.trimmed().isEmpty() ? QStringLiteral("SWD") : o.interfaceName.trimmed();
    switch (o.tool) {
    case TransferOptions::Tool::JLink: {
        c.arguments << QStringLiteral("-device") << o.device.trimmed() << QStringLiteral("-if") << interfaceName
                    << QStringLiteral("-speed") << QString::number(o.speedKHz) << QStringLiteral("-autoconnect")
                    << QStringLiteral("1") << QStringLiteral("-ExitOnError") << QStringLiteral("1")
                    << QStringLiteral("-CommanderScript") << scriptPath;
        QStringList lines{QStringLiteral("r"), QStringLiteral("h")};
        if (o.erase)
            lines << QStringLiteral("erase");
        lines << (own ? QStringLiteral("loadfile \"%1\"").arg(file) : QStringLiteral("loadfile \"%1\" %2").arg(file, address));
        if (o.verify && !own)
            lines << QStringLiteral("verifybin \"%1\" %2").arg(file, address);
        if (o.go)
            lines << QStringLiteral("r") << QStringLiteral("g");
        lines << QStringLiteral("qc");
        c.script = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        break;
    }
    case TransferOptions::Tool::StLink:
        c.arguments << QStringLiteral("-c") << QStringLiteral("port=%1").arg(interfaceName)
                    << QStringLiteral("freq=%1").arg(o.speedKHz);
        if (o.erase)
            c.arguments << QStringLiteral("-e") << QStringLiteral("all");
        c.arguments << QStringLiteral("-w") << file;
        if (!own)
            c.arguments << address;
        if (o.verify)
            c.arguments << QStringLiteral("-v");
        if (o.go)
            c.arguments << QStringLiteral("-rst");
        break;
    case TransferOptions::Tool::OpenOcd: {
        const QString interfaceCfg = o.interfaceName.trimmed().isEmpty() ? QStringLiteral("interface/stlink.cfg")
                                                                         : o.interfaceName.trimmed();
        c.arguments << QStringLiteral("-f") << interfaceCfg << QStringLiteral("-f") << o.device.trimmed();
        QString program = QStringLiteral("program \"%1\"").arg(QDir::fromNativeSeparators(file));
        if (!own)
            program += QLatin1Char(' ') + address;
        if (o.verify)
            program += QStringLiteral(" verify");
        if (o.go)
            program += QStringLiteral(" reset");
        program += QStringLiteral(" exit");
        c.arguments << QStringLiteral("-c") << program;
        break;
    }
    case TransferOptions::Tool::Dfu:
        if (!o.device.trimmed().isEmpty())
            c.arguments << QStringLiteral("-d") << o.device.trimmed();
        c.arguments << QStringLiteral("-a") << QStringLiteral("0") << QStringLiteral("-s")
                    << (o.go ? address + QStringLiteral(":leave") : address) << QStringLiteral("-D") << file;
        break;
    case TransferOptions::Tool::Custom:
        for (QString argument : QProcess::splitCommand(o.arguments)) {
            argument.replace(QStringLiteral("${file}"), file);
            argument.replace(QStringLiteral("${address}"), address);
            c.arguments << argument;
        }
        break;
    }
    return c;
}

ProgrammerTransfer::ProgrammerTransfer(const TransferOptions &options, QObject *parent)
    : FileTransfer(parent), m_options(options)
{
}

ProgrammerTransfer::~ProgrammerTransfer()
{
#if QT_CONFIG(process)
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(2000);
    }
#endif
}

void ProgrammerTransfer::start(const QByteArray &data, const QString &fileName)
{
#if !QT_CONFIG(process)
    Q_UNUSED(data);
    Q_UNUSED(fileName);
    m_active = true;
    finish(Result::Failed, tr("网页版不支持本地调用外部烧录工具"));
    return;
#else
    m_active = true;
    m_size = data.size();
    if ((m_options.tool == TransferOptions::Tool::JLink || m_options.tool == TransferOptions::Tool::OpenOcd)
        && m_options.device.trimmed().isEmpty()) {
        finish(Result::Failed, m_options.tool == TransferOptions::Tool::JLink
                                   ? tr("J-Link 需填写芯片型号(例如 STM32F407VG)")
                                   : tr("OpenOCD 需填写 target 配置(例如 target/stm32f4x.cfg)"));
        return;
    }
    // 固件写进临时文件：工具要的是文件路径。后缀照原来的(.hex / .elf 里自带地址)
    m_dir = std::make_unique<QTemporaryDir>();
    const QString suffix = QFileInfo(fileName).suffix().isEmpty() ? QStringLiteral("bin") : QFileInfo(fileName).suffix();
    const QString file = QDir(m_dir->path()).filePath(QStringLiteral("firmware.") + suffix);
    QFile out(file);
    if (!m_dir->isValid() || !out.open(QIODevice::WriteOnly) || out.write(data) != data.size()) {
        finish(Result::Failed, tr("写临时文件失败"));
        return;
    }
    out.close();
    const QString scriptPath = QDir(m_dir->path()).filePath(QStringLiteral("flash.jlink"));
    const Command command = ProgrammerTransfer::command(m_options, QDir::toNativeSeparators(file), scriptPath);
    if (command.program.isEmpty()) {
        finish(Result::Failed, m_options.tool == TransferOptions::Tool::Custom
                                   ? tr("未填写要运行的程序")
                                   : tr("没找到 %1：先装好，或者在传输方式里填它的路径").arg(TransferOptions::toolName(m_options.tool)));
        return;
    }
    if (!command.script.isEmpty()) {
        QFile script(scriptPath);
        if (!script.open(QIODevice::WriteOnly | QIODevice::Text)) {
            finish(Result::Failed, tr("写 J-Link 脚本失败"));
            return;
        }
        script.write(command.script.toUtf8());
    }
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyRead, this, [this] {
        static const QRegularExpression percent(QStringLiteral("(\\d{1,3})\\s*%"));
        const QString text = QString::fromLocal8Bit(m_process->readAll());
        for (const QString &raw : text.split(QRegularExpression(QStringLiteral("[\\r\\n]+")), Qt::SkipEmptyParts)) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            m_lastLine = line;
            const auto match = percent.match(line);
            if (match.hasMatch()) {
                const int value = qBound(0, match.captured(1).toInt(), 100);
                emit progress(m_size * value / 100, m_size);
                continue;  // 进度条那种一直刷的行不进命令行
            }
            emit logMessage(line);
        }
    });
    connect(m_process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        if (m_cancelled)
            return;
        if (status == QProcess::NormalExit && exitCode == 0) {
            emit progress(m_size, m_size);
            finish(Result::Success, tr("烧录完成"));
        } else {
            finish(Result::Failed, tr("烧录工具退出码 %1%2").arg(exitCode)
                                       .arg(m_lastLine.isEmpty() ? QString() : tr("：%1").arg(m_lastLine)));
        }
    });
    connect(m_process, &QProcess::errorOccurred, this, [this, command](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && !m_cancelled)
            finish(Result::Failed, tr("启动不了 %1：%2").arg(command.program, m_process->errorString()));
    });
    emit logMessage(tr("运行 %1 %2").arg(QDir::toNativeSeparators(command.program), command.arguments.join(QLatin1Char(' '))));
    m_process->start(command.program, command.arguments);
#endif
}

void ProgrammerTransfer::cancel()
{
    if (!m_active)
        return;
    m_cancelled = true;
#if QT_CONFIG(process)
    if (m_process)
        m_process->kill();
#endif
    finish(Result::Cancelled, tr("已取消(烧录工具被停掉，芯片可能只写了一半)"));
}

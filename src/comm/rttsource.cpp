#include "comm/rttsource.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QMutexLocker>

#include <algorithm>

// ---------------------------------------------------------------------------------------------
// 参数

QJsonObject RttConfig::toJson() const
{
    return QJsonObject{
        {"libraryPath", libraryPath},
        {"device", device},
        {"interface", swd ? "swd" : "jtag"},
        {"speedKHz", speedKHz},
        {"serialNumber", serialNumber},
        {"controlBlock", controlBlock},
        {"upBuffer", upBuffer},
        {"downBuffer", downBuffer},
    };
}

RttConfig RttConfig::fromJson(const QJsonObject &json)
{
    RttConfig config;
    config.libraryPath = json.value("libraryPath").toString();
    config.device = json.value("device").toString();
    config.swd = json.value("interface").toString() != QLatin1String("jtag");
    config.speedKHz = qBound(5, json.value("speedKHz").toInt(4000), 100000);
    config.serialNumber = json.value("serialNumber").toString();
    config.controlBlock = json.value("controlBlock").toString();
    config.upBuffer = qBound(0, json.value("upBuffer").toInt(0), 31);
    config.downBuffer = qBound(0, json.value("downBuffer").toInt(0), 31);
    return config;
}

// ---------------------------------------------------------------------------------------------
// SEGGER J-Link 库。函数名、参数照 SEGGER 的 JLinkARMDLL.h(J-Link SDK)

namespace {

using OpenEx = const char *(*)(void (*)(const char *), void (*)(const char *));
using ExecCommand = int (*)(const char *, char *, int);
using TifSelect = int (*)(int);
using SetSpeed = void (*)(quint32);
using Connect = int (*)();
using Close = void (*)();
using SelectByUsbSn = int (*)(quint32);
using RttControl = int (*)(quint32, void *);
using RttRead = int (*)(quint32, char *, quint32);
using RttWrite = int (*)(quint32, const char *, quint32);
using GetVersion = quint32 (*)();
using ReadMem = int (*)(quint32, quint32, void *);  // JLINKARM_ReadMem：返回 0 = 成功

// JLINK_RTTERMINAL_Control 的命令
constexpr quint32 kRttStart = 0;
constexpr quint32 kRttStop = 1;
constexpr quint32 kRttGetNumBuf = 3;

struct RttStart
{
    quint32 configBlockAddress = 0;  // 0 = 自动搜索
    quint32 dummy[3] = {0, 0, 0};
};

// 库报的错误(连接失败时说原因)：回调里记下来，失败时拿来用
QMutex g_errorMutex;
QString g_lastError;
void onLog(const char *) {}
void onError(const char *text)
{
    QMutexLocker lock(&g_errorMutex);
    g_lastError = QString::fromLocal8Bit(text).trimmed();
}
QString takeLastError()
{
    QMutexLocker lock(&g_errorMutex);
    return std::exchange(g_lastError, QString());
}

// 目录名里的版本号("JLink_V794e")，用来挑最新的
QString versionKey(const QString &path)
{
    const QString dir = QFileInfo(path).absoluteDir().dirName();
    return dir;
}

}  // namespace

struct JLinkRttBackend::Api
{
    QLibrary library;
    OpenEx openEx = nullptr;
    ExecCommand execCommand = nullptr;
    TifSelect tifSelect = nullptr;
    SetSpeed setSpeed = nullptr;
    Connect connect = nullptr;
    Close close = nullptr;
    SelectByUsbSn selectByUsbSn = nullptr;
    RttControl rttControl = nullptr;
    RttRead rttRead = nullptr;
    RttWrite rttWrite = nullptr;
    GetVersion getVersion = nullptr;
    ReadMem readMem = nullptr;
};

JLinkRttBackend::JLinkRttBackend()
    : m_api(std::make_unique<Api>())
{
}

JLinkRttBackend::~JLinkRttBackend()
{
    stop();
}

QStringList JLinkRttBackend::candidateLibraries()
{
    QStringList roots;
    QStringList names;
#if defined(Q_OS_WIN)
    roots << QStringLiteral("C:/Program Files/SEGGER") << QStringLiteral("C:/Program Files (x86)/SEGGER");
    names << QStringLiteral("JLink_x64.dll");
#elif defined(Q_OS_MACOS)
    roots << QStringLiteral("/Applications/SEGGER");
    names << QStringLiteral("libjlinkarm.dylib");
#else
    roots << QStringLiteral("/opt/SEGGER");
    names << QStringLiteral("libjlinkarm.so");
#endif
    QStringList found;
    for (const QString &root : std::as_const(roots)) {
        const QDir dir(root);
        // SEGGER 装在 JLink 或 JLink_V794e 这样的文件夹里；新版本装在新文件夹，旧的不删
        const QStringList subdirs = dir.entryList({QStringLiteral("JLink*")}, QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &sub : subdirs) {
            for (const QString &name : std::as_const(names)) {
                const QString path = dir.filePath(sub + QLatin1Char('/') + name);
                if (QFileInfo::exists(path))
                    found << QFileInfo(path).absoluteFilePath();
            }
        }
    }
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    for (const QString &path : {QStringLiteral("/usr/lib/libjlinkarm.so"), QStringLiteral("/usr/local/lib/libjlinkarm.so")}) {
        if (QFileInfo::exists(path))
            found << path;
    }
#endif
    // 版本新的在前("JLink" 这个不带版本号的一般是指向最新版的快捷方式，放最前)
    std::sort(found.begin(), found.end(), [](const QString &a, const QString &b) {
        const QString va = versionKey(a);
        const QString vb = versionKey(b);
        if ((va == QLatin1String("JLink")) != (vb == QLatin1String("JLink")))
            return va == QLatin1String("JLink");
        return va > vb;
    });
    found.removeDuplicates();
    return found;
}

QString JLinkRttBackend::findLibrary()
{
    const QStringList found = candidateLibraries();
    return found.isEmpty() ? QString() : found.first();
}

bool JLinkRttBackend::start(const RttConfig &config, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    const QString path = config.libraryPath.isEmpty() ? findLibrary() : config.libraryPath;
    if (path.isEmpty())
        return fail(QCoreApplication::translate("RttSource",
                                                "没找到 J-Link 库：先装 SEGGER 的「J-Link Software and Documentation Pack」，"
                                                "或者在连接卡片里点「选择…」指定 JLink_x64.dll / libjlinkarm.dylib"));
    Api &api = *m_api;
    api.library.setFileName(path);
    if (!api.library.load())
        return fail(QCoreApplication::translate("RttSource", "加载 J-Link 库失败(%1)：%2").arg(path, api.library.errorString()));

    auto resolve = [&api](const char *name) { return api.library.resolve(name); };
    api.openEx = reinterpret_cast<OpenEx>(resolve("JLINKARM_OpenEx"));
    api.execCommand = reinterpret_cast<ExecCommand>(resolve("JLINKARM_ExecCommand"));
    api.tifSelect = reinterpret_cast<TifSelect>(resolve("JLINKARM_TIF_Select"));
    api.setSpeed = reinterpret_cast<SetSpeed>(resolve("JLINKARM_SetSpeed"));
    api.connect = reinterpret_cast<Connect>(resolve("JLINKARM_Connect"));
    api.close = reinterpret_cast<Close>(resolve("JLINKARM_Close"));
    api.selectByUsbSn = reinterpret_cast<SelectByUsbSn>(resolve("JLINKARM_EMU_SelectByUSBSN"));
    api.rttControl = reinterpret_cast<RttControl>(resolve("JLINK_RTTERMINAL_Control"));
    api.rttRead = reinterpret_cast<RttRead>(resolve("JLINK_RTTERMINAL_Read"));
    api.rttWrite = reinterpret_cast<RttWrite>(resolve("JLINK_RTTERMINAL_Write"));
    api.getVersion = reinterpret_cast<GetVersion>(resolve("JLINKARM_GetDLLVersion"));
    api.readMem = reinterpret_cast<ReadMem>(resolve("JLINKARM_ReadMem"));
    if (!api.openEx || !api.execCommand || !api.tifSelect || !api.setSpeed || !api.connect || !api.close
        || !api.rttControl || !api.rttRead || !api.rttWrite)
        return fail(QCoreApplication::translate("RttSource", "%1 不像是 J-Link 库，或者版本太旧(要 V6 以上)").arg(path));

    takeLastError();
    if (!config.serialNumber.trimmed().isEmpty() && api.selectByUsbSn) {
        bool ok = false;
        const quint32 sn = config.serialNumber.trimmed().toUInt(&ok);
        if (!ok || api.selectByUsbSn(sn) < 0)
            return fail(QCoreApplication::translate("RttSource", "找不到序列号是 %1 的 J-Link").arg(config.serialNumber));
    }
    if (const char *openError = api.openEx(&onLog, &onError))
        return fail(QCoreApplication::translate("RttSource", "打开 J-Link 失败：%1(请检查是否已连接，或是否被其他软件占用)")
                        .arg(QString::fromLocal8Bit(openError)));
    m_opened = true;

    char message[512] = {};
    const QByteArray device = QStringLiteral("device = %1").arg(config.device.trimmed()).toLocal8Bit();
    api.execCommand(device.constData(), message, int(sizeof message));
    if (message[0] != 0)
        return fail(QCoreApplication::translate("RttSource", "J-Link 不认识芯片「%1」：%2").arg(config.device, QString::fromLocal8Bit(message)));
    api.tifSelect(config.swd ? 1 : 0);
    api.setSpeed(quint32(config.speedKHz));
    if (api.connect() < 0) {
        const QString reason = takeLastError();
        return fail(QCoreApplication::translate("RttSource", "J-Link 连不上芯片%1(检查接线、供电、芯片型号、%2)")
                        .arg(reason.isEmpty() ? QString() : QStringLiteral("：") + reason,
                             config.swd ? QStringLiteral("SWD") : QStringLiteral("JTAG")));
    }

    if (!config.startRtt)
        return true;  // 只读内存：连上芯片就行
    RttStart startInfo;
    if (!config.controlBlock.trimmed().isEmpty()) {
        bool ok = false;
        startInfo.configBlockAddress = config.controlBlock.trimmed().toUInt(&ok, 0);
        if (!ok)
            return fail(QCoreApplication::translate("RttSource", "控制块地址「%1」写错了，写成 0x20000400 这样").arg(config.controlBlock));
    }
    if (api.rttControl(kRttStart, &startInfo) < 0)
        return fail(QCoreApplication::translate("RttSource", "J-Link 启动 RTT 失败"));
    m_rttStarted = true;
    return true;
}

int JLinkRttBackend::upBufferCount()
{
    quint32 direction = 0;  // 0 = 上行(芯片 -> 电脑)
    return m_rttStarted ? m_api->rttControl(kRttGetNumBuf, &direction) : -1;
}

int JLinkRttBackend::read(int index, char *buffer, int size)
{
    return m_api->rttRead(quint32(index), buffer, quint32(size));
}

int JLinkRttBackend::write(int index, const char *data, int size)
{
    return m_api->rttWrite(quint32(index), data, quint32(size));
}

int JLinkRttBackend::readMemory(quint32 address, char *buffer, int size)
{
    if (!m_opened || !m_api->readMem || size <= 0)
        return -1;
    return m_api->readMem(address, quint32(size), buffer) == 0 ? size : -1;
}

void JLinkRttBackend::stop()
{
    if (m_rttStarted) {
        m_api->rttControl(kRttStop, nullptr);
        m_rttStarted = false;
    }
    if (m_opened) {
        m_api->close();
        m_opened = false;
    }
    // 不卸载库：J-Link 库卸载后再加载在有的系统上会出问题，留着下次连接用
}

// ---------------------------------------------------------------------------------------------
// 后台线程

RttWorker::RttWorker(const RttConfig &config, std::unique_ptr<RttBackend> backend, QObject *parent)
    : QThread(parent)
    , m_config(config)
    , m_backend(std::move(backend))
{
}

void RttWorker::enqueue(const QByteArray &data)
{
    QMutexLocker lock(&m_mutex);
    m_pending += data;
}

void RttWorker::run()
{
    QString error;
    if (!m_backend->start(m_config, &error)) {
        m_backend->stop();
        emit failed(error);
        return;
    }
    // 控制块要在芯片内存里搜，可能要一会儿(芯片刚复位、程序还没跑到 SEGGER_RTT_Init 也会找不到)
    const QDeadlineTimer deadline(m_config.searchTimeoutMs);
    int upBuffers = -1;
    while (!m_stop.loadRelaxed()) {
        upBuffers = m_backend->upBufferCount();
        if (upBuffers > 0 || deadline.hasExpired())
            break;
        msleep(50);
    }
    if (m_stop.loadRelaxed()) {
        m_backend->stop();
        return;
    }
    if (upBuffers <= 0) {
        m_backend->stop();
        emit failed(tr("没找到 RTT 控制块：芯片里的程序调用过 SEGGER_RTT_Init / SEGGER_RTT_Write 吗？"
                       "程序在跑吗？也可以在连接卡片里填 map 文件里 _SEGGER_RTT 的地址"));
        return;
    }
    if (m_config.upBuffer >= upBuffers) {
        m_backend->stop();
        emit failed(tr("芯片里只有 %1 个上行缓冲区，没有第 %2 个").arg(upBuffers).arg(m_config.upBuffer));
        return;
    }
    emit ready(upBuffers, 0);

    QByteArray buffer(64 * 1024, Qt::Uninitialized);
    while (!m_stop.loadRelaxed()) {
        const int got = m_backend->read(m_config.upBuffer, buffer.data(), int(buffer.size()));
        if (got < 0) {
            m_backend->stop();
            emit failed(tr("读 RTT 失败：J-Link 拔掉了，或者芯片断电 / 复位了"));
            return;
        }
        if (got > 0)
            emit dataRead(buffer.left(got));

        QByteArray toWrite;
        {
            QMutexLocker lock(&m_mutex);
            toWrite.swap(m_pending);
        }
        if (!toWrite.isEmpty()) {
            const int written = m_backend->write(m_config.downBuffer, toWrite.constData(), int(toWrite.size()));
            if (written < 0) {
                m_backend->stop();
                emit failed(tr("写 RTT 失败"));
                return;
            }
            if (written < toWrite.size()) {  // 芯片那边的缓冲区满了：剩下的下一圈再写
                QMutexLocker lock(&m_mutex);
                m_pending.prepend(toWrite.mid(written));
            }
        }
        if (got == 0)
            msleep(2);  // 没数据时歇一下，不把一个核跑满；有数据就马上接着读
    }
    m_backend->stop();
}

// ---------------------------------------------------------------------------------------------
// 数据源

RttSource::RttSource(QObject *parent)
    : DataSource(parent)
    , m_factory([] { return std::make_unique<JLinkRttBackend>(); })
{
}

RttSource::~RttSource()
{
    if (m_worker) {
        m_worker->disconnect(this);
        m_worker->requestStop();
        m_worker->wait(3000);
        delete m_worker;
    }
}

void RttSource::open(const RttConfig &config)
{
    if (m_worker)
        return;
    m_config = config;
    m_worker = new RttWorker(config, m_factory(), this);
    connect(m_worker, &RttWorker::ready, this, [this](int upBuffers) {
        m_open = true;
        emit connectingChanged();
        emit opened();
        emit notice(tr("RTT：找到控制块，芯片里有 %1 个上行缓冲区，读第 %2 个").arg(upBuffers).arg(m_config.upBuffer));
    });
    connect(m_worker, &RttWorker::dataRead, this, &DataSource::bytesReceived);
    connect(m_worker, &RttWorker::failed, this, [this](const QString &message) {
        const bool wasOpen = m_open;
        finishWorker();
        emit errorOccurred(message);
        if (wasOpen)
            emit closed();
        else
            emit connectingChanged();
    });
    m_worker->start();
    emit connectingChanged();
}

void RttSource::finishWorker()
{
    if (!m_worker)
        return;
    m_worker->disconnect(this);
    m_worker->requestStop();
    m_worker->wait(3000);
    m_worker->deleteLater();
    m_worker = nullptr;
    m_open = false;
}

void RttSource::close()
{
    const bool wasOpen = m_open;
    const bool wasConnecting = m_worker && !m_open;
    finishWorker();
    if (wasOpen)
        emit closed();
    else if (wasConnecting)
        emit connectingChanged();
}

qint64 RttSource::write(const QByteArray &data)
{
    if (!m_open || !m_worker)
        return -1;
    m_worker->enqueue(data);
    return data.size();
}

QString RttSource::description() const
{
    return tr("J-Link RTT %1").arg(m_config.device.isEmpty() ? QStringLiteral("Cortex-M") : m_config.device);
}

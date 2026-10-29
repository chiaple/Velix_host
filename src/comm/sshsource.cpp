#include "comm/sshsource.h"

#include <QDir>
#include <QMutexLocker>
#include <QtEndian>

#include <libssh/libssh.h>

#include <utility>

SshSource::SshSource(QObject *parent)
    : DataSource(parent)
{
}

SshSource::~SshSource()
{
    stopThread();
}

void SshSource::open(const Options &options)
{
    close();
    stopThread();
    m_options = options;
    emit notice(tr("正在连接 SSH %1@%2:%3…").arg(options.user, options.host).arg(options.port));

    m_thread = new QThread(this);
    m_sessionTerminal = m_terminal;
    m_worker = new SshWorker(options, m_terminal, m_rows, m_cols);
    m_worker->moveToThread(m_thread);  // 这个对象以后的槽都在 SSH 线程里执行

    // 线程里发出的信号，连到界面线程的对象上：Qt 自动排队，等界面线程空下来再处理(跨线程安全)
    connect(m_thread, &QThread::started, m_worker, &SshWorker::run);
    connect(m_worker, &SshWorker::connected, this, [this] {
        m_connecting = false;
        m_open = true;
        emit opened();
    });
    connect(m_worker, &SshWorker::received, this, &DataSource::bytesReceived);
    connect(m_worker, &SshWorker::notice, this, &DataSource::notice);
    connect(m_worker, &SshWorker::failed, this, &DataSource::errorOccurred);
    connect(m_worker, &SshWorker::finished, this, [this] {
        const bool wasOpen = m_open;
        const bool wasConnecting = m_connecting;
        m_open = false;
        m_connecting = false;
        if (wasConnecting)
            emit connectingChanged();  // 没连上就结束了(登录失败、取消)
        if (m_thread)
            m_thread->quit();
        if (wasOpen)
            emit closed();
    });
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    // 线程跑完就退出。直接连 worker → 线程，连接中取消时(见 close)断开的是 worker → 这个对象的信号，这条不受影响
    connect(m_worker, &SshWorker::finished, m_thread, &QThread::quit);
    m_connecting = true;
    emit connectingChanged();
    m_thread->start();
}

void SshSource::stopThread()
{
    if (!m_thread)
        return;
    if (m_worker)
        m_worker->stop();
    m_thread->quit();
    m_thread->wait(3000);  // 等 SSH 线程收尾(最多 3 秒)
    m_thread->deleteLater();
    m_thread = nullptr;
    m_worker = nullptr;  // 线程结束时它自己 deleteLater
}

void SshSource::close()
{
    if (!m_worker)
        return;
    m_worker->stop();  // SSH 线程下一轮循环(或者卡住的那一步做完)看到就退出，然后发 finished → closed
    if (!m_connecting)
        return;

    // 还在连就点了取消：ssh_connect 等服务器回话时会卡住，最多要 10 秒才返回，不等它。
    // 断开它发给这个对象的信号(之后它连上了也不理)，界面马上回到「没连」；
    // 线程交给它自己收尾：跑完退出，再把自己删掉(m_thread、m_worker 清空，下次连接另开一个新线程，不用等它)
    disconnect(m_worker, nullptr, this, nullptr);
    m_thread->setParent(nullptr);  // 不再归这个对象管：这个对象先没了，也不会去删一个还在跑的线程
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread = nullptr;
    m_worker = nullptr;
    m_connecting = false;
    emit connectingChanged();
}

qint64 SshSource::write(const QByteArray &data)
{
    if (!m_open || !m_worker)
        return -1;
    m_worker->enqueue(data);
    return data.size();
}

void SshSource::setTerminal(bool enabled, int rows, int cols)
{
    m_rows = rows;
    m_cols = cols;
    if (enabled != m_terminal && m_open)
        emit notice(enabled ? tr("SSH：终端类型在连接时就定了，断开重连后清屏、颜色、全屏程序才能用")
                            : tr("SSH：断开重连后换回普通命令行的输出(不带颜色控制码)"));
    m_terminal = enabled;
    // 正在连接(还没 m_open)时也要告诉 SSH 线程：它开 shell 时用最新的大小
    if (m_worker && m_sessionTerminal)
        m_worker->resizeTerminal(rows, cols);
}

QString SshSource::description() const
{
    return tr("SSH %1@%2:%3").arg(m_options.user, m_options.host).arg(m_options.port);
}

// ---------- SSH 线程 ----------

namespace {

// 开 pty(服务器那边的"终端")，同时告诉服务器这个终端的设置。
// libssh 0.11 起，不指定的话会把本程序标准输入那个终端的设置原样发过去：从终端窗口或 IDE 里启动程序时，
// 那个终端的「回显」可能正关着，服务器上的 bash 就不显示敲的字(跟输密码时一样)。
// 所以明确发一份跟 OpenSSH 客户端差不多的标准设置。0.10 及以前不发设置，服务器用它的默认值(回显开)，不用管
int requestPty(ssh_channel channel, const char *term, int cols, int rows)
{
#if LIBSSH_VERSION_INT >= SSH_VERSION_INT(0, 11, 0)
    // RFC 4254 第 8 节的格式：每项 1 字节编号 + 4 字节数值(大端)，最后一个字节 0 表示结束
    struct Mode
    {
        uchar opcode;
        quint32 value;
    };
    static constexpr Mode kModes[] = {
        {1, 3},       // VINTR：Ctrl+C 中断
        {3, 0x7f},    // VERASE：退格键发的是 DEL(0x7F)
        {4, 0x15},    // VKILL：Ctrl+U 删整行
        {5, 4},       // VEOF：Ctrl+D
        {10, 0x1a},   // VSUSP：Ctrl+Z
        {36, 1},      // ICRNL：回车当换行
        {38, 1},      // IXON
        {42, 1},      // IUTF8：按 UTF-8 处理输入(退格能删掉整个中文字)
        {50, 1},      // ISIG：Ctrl+C 这些发信号
        {51, 1},      // ICANON：行编辑
        {53, 1},      // ECHO：回显(关掉的话 bash 不显示敲的字)
        {54, 1},      // ECHOE
        {55, 1},      // ECHOK
        {59, 1},      // IEXTEN
        {60, 1},      // ECHOCTL：Ctrl+C 显示成 ^C
        {61, 1},      // ECHOKE
        {70, 1},      // OPOST：输出处理
        {72, 1},      // ONLCR：输出的 \n 变成 \r\n
        {91, 1},      // CS8：8 位字符
        {128, 38400}, // 输入波特率(对 pty 没意义，惯例填一个)
        {129, 38400}, // 输出波特率
    };
    QByteArray modes;
    for (const Mode &mode : kModes) {
        modes.append(char(mode.opcode));
        char value[4];
        qToBigEndian(mode.value, value);
        modes.append(value, 4);
    }
    modes.append('\0');  // TTY_OP_END
    return ssh_channel_request_pty_size_modes(channel, term, cols, rows,
                                              reinterpret_cast<const unsigned char *>(modes.constData()),
                                              size_t(modes.size()));
#else
    return ssh_channel_request_pty_size(channel, term, cols, rows);
#endif
}

} // namespace

void SshWorker::enqueue(const QByteArray &data)
{
    QMutexLocker locker(&m_mutex);  // 上锁，出了这个作用域自动解锁
    m_outgoing += data;
}

void SshWorker::resizeTerminal(int rows, int cols)
{
    QMutexLocker locker(&m_mutex);
    m_rows = rows;
    m_cols = cols;
    m_resized = true;
}

void SshWorker::run()
{
    ssh_session session = ssh_new();
    ssh_channel channel = nullptr;
    // 收尾：不管从哪一步退出都要关通道、断开、释放(像 C 里 goto cleanup 那样集中处理)
    auto cleanup = [&] {
        if (channel) {
            ssh_channel_close(channel);
            ssh_channel_free(channel);
        }
        if (ssh_is_connected(session))
            ssh_disconnect(session);
        ssh_free(session);
        emit finished();
    };
    auto fail = [&](const QString &what) {
        emit failed(QStringLiteral("SSH %1：%2").arg(what, QString::fromUtf8(ssh_get_error(session))));
        cleanup();
    };

    const QByteArray host = m_options.host.toUtf8();
    const QByteArray user = m_options.user.toUtf8();
    unsigned int port = m_options.port;
    long timeout = 10;  // 秒：连不上最多等这么久
    ssh_options_set(session, SSH_OPTIONS_HOST, host.constData());
    ssh_options_set(session, SSH_OPTIONS_PORT, &port);
    ssh_options_set(session, SSH_OPTIONS_USER, user.constData());
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);

    // 连接中点了「取消」：ssh_connect 这种会卡住的调用中途停不下来，每一步做完都看一眼，被取消了就收尾，不再往下登录
    auto cancelled = [this] { return m_stopping.loadRelaxed() != 0; };

    if (ssh_connect(session) != SSH_OK)
        return cancelled() ? cleanup() : fail(tr("连不上"));
    if (cancelled())
        return cleanup();

    // 核对服务器的身份(防止有人冒充)：跟系统 ssh 命令共用 ~/.ssh/known_hosts
    switch (ssh_session_is_known_server(session)) {
    case SSH_KNOWN_HOSTS_OK:
        break;
    case SSH_KNOWN_HOSTS_CHANGED:
    case SSH_KNOWN_HOSTS_OTHER:
        // 以前连过、这次指纹变了：可能是板子重装了系统，也可能被人冒充。不自动接受
        emit failed(tr("SSH：%1 的身份指纹跟上次不一样(重装过系统？)。确认没问题的话，"
                       "在终端里运行 ssh-keygen -R %1 删掉旧记录再连")
                        .arg(m_options.host));
        return cleanup();
    case SSH_KNOWN_HOSTS_NOT_FOUND:
    case SSH_KNOWN_HOSTS_UNKNOWN: {
        // 第一次连：记下它的指纹，以后对得上才连(跟 ssh 命令第一次连时回答 yes 一样)
        ssh_key key = nullptr;
        unsigned char *hash = nullptr;
        size_t hashLength = 0;
        if (ssh_get_server_publickey(session, &key) == SSH_OK
            && ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &hashLength) == SSH_OK) {
            char *text = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hashLength);
            emit notice(tr("第一次连 %1，记下它的指纹 %2").arg(m_options.host, QString::fromLatin1(text)));
            ssh_string_free_char(text);
            ssh_clean_pubkey_hash(&hash);
        }
        ssh_key_free(key);
        ssh_session_update_known_hosts(session);
        break;
    }
    case SSH_KNOWN_HOSTS_ERROR:
        return fail(tr("核对服务器身份时出错"));
    }

    // 登录：指定了私钥用私钥；没指定先试 ssh-agent 和 ~/.ssh 里默认的私钥；都不行再用密码
    bool authed = false;
    if (!m_options.keyFile.isEmpty()) {
        ssh_key key = nullptr;
        const QByteArray file = QDir::toNativeSeparators(m_options.keyFile).toUtf8();
        const QByteArray passphrase = m_options.keyPassphrase.toUtf8();
        if (ssh_pki_import_privkey_file(file.constData(), passphrase.isEmpty() ? nullptr : passphrase.constData(),
                                        nullptr, nullptr, &key)
            != SSH_OK) {
            emit failed(tr("SSH：读不出私钥文件 %1(口令不对？)").arg(m_options.keyFile));
            return cleanup();
        }
        authed = ssh_userauth_publickey(session, nullptr, key) == SSH_AUTH_SUCCESS;
        ssh_key_free(key);
    } else {
        authed = ssh_userauth_publickey_auto(session, nullptr, nullptr) == SSH_AUTH_SUCCESS;
    }
    if (!authed && !m_options.password.isEmpty())
        authed = ssh_userauth_password(session, nullptr, m_options.password.toUtf8().constData()) == SSH_AUTH_SUCCESS;
    if (cancelled())
        return cleanup();
    if (!authed) {
        emit failed(tr("SSH：登录 %1@%2 失败(用户名、密码或私钥不对)").arg(m_options.user, m_options.host));
        return cleanup();
    }

    // 开一个交互式 shell。终端模式要 xterm-256color：服务器就会发清屏、颜色、光标控制，clear、top、vi 都能用；
    // 普通命令行要 dumb：告诉对方这边不认这些转义码，输出尽量是干净的文字
    channel = ssh_channel_new(session);
    if (!channel || ssh_channel_open_session(channel) != SSH_OK)
        return fail(tr("开不了通道"));
    int ptyRows = 0;
    int ptyCols = 0;
    {
        QMutexLocker locker(&m_mutex);  // 连接期间界面可能改过大小，取最新的
        ptyRows = m_rows;
        ptyCols = m_cols;
        m_resized = false;
    }
    const int ptyOk = m_terminal ? requestPty(channel, "xterm-256color", ptyCols, ptyRows)
                                 : requestPty(channel, "dumb", 160, 48);
    if (ptyOk != SSH_OK || ssh_channel_request_shell(channel) != SSH_OK)
        return fail(tr("开不了 shell"));
    if (cancelled())
        return cleanup();
    emit connected();

    // 收发循环：每次最多等 50 ms 看有没有数据，顺便把要发的发出去
    char buffer[4096];
    while (!m_stopping.loadRelaxed()) {
        QByteArray outgoing;
        bool resized = false;
        int rows = 0;
        int cols = 0;
        {
            QMutexLocker locker(&m_mutex);
            outgoing.swap(m_outgoing);
            resized = std::exchange(m_resized, false);  // 取出来并清掉标志
            rows = m_rows;
            cols = m_cols;
        }
        if (resized)
            ssh_channel_change_pty_size(channel, cols, rows);  // 服务器上的程序(vi、top)会按新大小重画
        if (!outgoing.isEmpty() && ssh_channel_write(channel, outgoing.constData(), uint32_t(outgoing.size())) < 0)
            return fail(tr("发送失败"));

        const int count = ssh_channel_read_timeout(channel, buffer, sizeof buffer, 0, 50);
        if (count > 0)
            emit received(QByteArray(buffer, count));
        else if (count == SSH_ERROR)
            return fail(tr("连接断了"));
        // 错误输出(stderr)也一起显示
        const int errors = ssh_channel_read_nonblocking(channel, buffer, sizeof buffer, 1);
        if (errors > 0)
            emit received(QByteArray(buffer, errors));

        if (ssh_channel_is_eof(channel) || ssh_channel_is_closed(channel)) {
            emit notice(tr("SSH 对方关闭了会话(输入了 exit？)"));
            break;
        }
    }
    cleanup();
}

#include "comm/sshsource.h"

#include <QDir>
#include <QMutexLocker>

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
        m_open = true;
        emit opened();
    });
    connect(m_worker, &SshWorker::received, this, &DataSource::bytesReceived);
    connect(m_worker, &SshWorker::notice, this, &DataSource::notice);
    connect(m_worker, &SshWorker::failed, this, &DataSource::errorOccurred);
    connect(m_worker, &SshWorker::finished, this, [this] {
        const bool wasOpen = m_open;
        m_open = false;
        if (m_thread)
            m_thread->quit();
        if (wasOpen)
            emit closed();
    });
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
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
    if (m_worker)
        m_worker->stop();  // SSH 线程下一轮循环看到就退出，然后发 finished → closed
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

    if (ssh_connect(session) != SSH_OK)
        return fail(tr("连不上"));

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
    const int ptyOk = m_terminal ? ssh_channel_request_pty_size(channel, "xterm-256color", ptyCols, ptyRows)
                                 : ssh_channel_request_pty_size(channel, "dumb", 160, 48);
    if (ptyOk != SSH_OK || ssh_channel_request_shell(channel) != SSH_OK)
        return fail(tr("开不了 shell"));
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

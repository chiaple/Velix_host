#include "ui/soundplayer.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#ifdef VELIX_HAS_MULTIMEDIA
#include <QAudioOutput>
#include <QMediaPlayer>
#endif

#include "automation/describe.h"

namespace {

// 能导入的音频格式。实际能不能放取决于系统自带的解码器，这几种在 macOS、Windows 上都没问题
const QStringList kSuffixes = {QStringLiteral("wav"), QStringLiteral("mp3"), QStringLiteral("m4a"),
                               QStringLiteral("aac"), QStringLiteral("flac"), QStringLiteral("ogg")};

constexpr int kBeepIntervalMs = 600;  // 没有 Qt Multimedia 时"嘀"的间隔

} // namespace

SoundPlayer::SoundPlayer(QObject *parent)
    : QObject(parent)
    , m_stopTimer(new QTimer(this))
    , m_beepTimer(new QTimer(this))
{
    m_stopTimer->setSingleShot(true);
    connect(m_stopTimer, &QTimer::timeout, this, &SoundPlayer::stop);
    m_beepTimer->setInterval(kBeepIntervalMs);
    connect(m_beepTimer, &QTimer::timeout, this, [this] {
        QApplication::beep();
        if (--m_beepsLeft <= 0)
            m_beepTimer->stop();
    });
}

void SoundPlayer::ensurePlayer()
{
#ifdef VELIX_HAS_MULTIMEDIA
    // 第一次真要放声音时才建播放器：建的时候要打开系统的音频设备，
    // 有的电脑音频驱动有问题，放在启动时建可能连程序都打不开；用不到提示音的人也不用多花这点时间
    if (m_player)
        return;
    // QMediaPlayer 负责读文件、解码；QAudioOutput 是"从哪个音箱出声、多大声"。两个配合着用
    m_player = new QMediaPlayer(this);
    m_output = new QAudioOutput(this);
    m_player->setAudioOutput(m_output);
    connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &text) {
        emit problem(tr("提示音放不出来：%1").arg(text));
        fallbackBeep(0);
    });
#endif
}

QString SoundPlayer::soundFolder()
{
    // AppDataLocation：程序自己的数据文件夹(macOS 在 ~/Library/Application Support 下，Windows 在 %APPDATA% 下)
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/sounds");
}

QStringList SoundPlayer::userSounds()
{
    QStringList filters;
    for (const QString &suffix : kSuffixes)
        filters.append(QStringLiteral("*.") + suffix);
    return QDir(soundFolder()).entryList(filters, QDir::Files, QDir::Name | QDir::IgnoreCase);
}

QString SoundPlayer::title(const QString &sound)
{
    const QString builtin = Automation::builtinSoundTitle(sound);
    return builtin.isEmpty() ? sound : builtin;
}

QString SoundPlayer::fileFilter()
{
    QStringList patterns;
    for (const QString &suffix : kSuffixes)
        patterns.append(QStringLiteral("*.") + suffix);
    return tr("音频文件 (%1)").arg(patterns.join(QLatin1Char(' ')));
}

QString SoundPlayer::importSound(const QString &path, QString *error)
{
    const QFileInfo source(path);
    if (!kSuffixes.contains(source.suffix().toLower())) {
        if (error)
            *error = tr("不支持这种文件，可以导入 %1").arg(kSuffixes.join(QStringLiteral("、")));
        return QString();
    }
    if (!QDir().mkpath(soundFolder())) {
        if (error)
            *error = tr("建不了文件夹 %1").arg(soundFolder());
        return QString();
    }
    const QString name = source.fileName();
    const QString target = soundFolder() + QLatin1Char('/') + name;
    if (QFileInfo(target) == source)
        return name;  // 选的就是声音文件夹里的那个，不用复制
    QFile::remove(target);  // 同名的换成新的
    if (!QFile::copy(path, target)) {
        if (error)
            *error = tr("复制不了 %1").arg(path);
        return QString();
    }
    return name;
}

void SoundPlayer::play(const QString &sound, int durationMs)
{
    stop();
#ifdef VELIX_HAS_MULTIMEDIA
    QUrl url;
    if (!Automation::builtinSoundTitle(sound).isEmpty()) {
        url = QUrl(QStringLiteral("qrc:/sounds/%1.wav").arg(sound));  // qrc:：打包在程序里的资源
    } else {
        const QString path = soundFolder() + QLatin1Char('/') + sound;
        if (!QFileInfo::exists(path)) {
            emit problem(tr("提示音「%1」不在了(可能被删了)，到步骤里重新导入").arg(sound));
            fallbackBeep(durationMs);
            return;
        }
        url = QUrl::fromLocalFile(path);
    }
    ensurePlayer();
    m_player->setSource(url);
    // 要放一段时间：一直循环，到时间由 m_stopTimer 停掉；放一遍：只放一次
    m_player->setLoops(durationMs > 0 ? QMediaPlayer::Infinite : 1);
    m_player->play();
    if (durationMs > 0)
        m_stopTimer->start(durationMs);
#else
    Q_UNUSED(sound)
    fallbackBeep(durationMs);
#endif
}

void SoundPlayer::stop()
{
    m_stopTimer->stop();
    m_beepTimer->stop();
#ifdef VELIX_HAS_MULTIMEDIA
    if (m_player)
        m_player->stop();
#endif
}

void SoundPlayer::fallbackBeep(int durationMs)
{
    QApplication::beep();
    m_beepsLeft = durationMs / kBeepIntervalMs;
    if (m_beepsLeft > 0)
        m_beepTimer->start();
}

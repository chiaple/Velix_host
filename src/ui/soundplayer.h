#pragma once

#include <QObject>
#include <QStringList>

class QAudioOutput;
class QMediaPlayer;
class QTimer;

// 放提示音：流程的「提示音」步骤、步骤编辑窗口里的「试听」都用它。
//
// 声音有两种：
//   - 内置的：done(完成)、error(出错)、notice(提醒)、alarm(警报)、chime(铃声)，打包在程序里
//     (assets/sounds/*.wav，由 gen_sounds.py 生成)
//   - 用户导入的：导入时复制到程序自己的数据文件夹里(soundFolder())，配置里写文件名。
//     复制一份是为了原文件挪走、删掉都不影响；导出配置时不带这些文件，换电脑要重新导入
//
// 放声音用 Qt Multimedia 模块的 QMediaPlayer(wav、mp3 等常见格式都能放)。
// 编译时没装 Qt Multimedia 的话，只能用系统的"嘀"一声(QApplication::beep)
class SoundPlayer : public QObject
{
    Q_OBJECT

public:
    explicit SoundPlayer(QObject *parent = nullptr);

    // 导入的声音放在哪个文件夹、有哪些(文件名，按名字排好)
    static QString soundFolder();
    static QStringList userSounds();
    // 给人看的名字：内置的显示中文名(完成、出错……)，导入的显示文件名
    static QString title(const QString &sound);
    // 导入：把 path 复制进声音文件夹，返回配置里要写的名字(文件名)。同名的会被替换。失败返回空，原因放进 error
    static QString importSound(const QString &path, QString *error);
    // 「导入」对话框里的文件类型过滤
    static QString fileFilter();

    // 放 sound。durationMs 为 0 放一遍；大于 0 循环放这么久再停。正在放的会先停掉
    void play(const QString &sound, int durationMs);
    void stop();

signals:
    // 放不出来(文件被删了、格式不支持)：主窗口把它记进运行日志，同时退回系统的"嘀"一声
    void problem(const QString &message);

private:
    void ensurePlayer();  // 第一次要放时才建播放器(见 .cpp)
    void fallbackBeep(int durationMs);

    QMediaPlayer *m_player = nullptr;
    QAudioOutput *m_output = nullptr;
    QTimer *m_stopTimer;  // 循环放到时间了停掉
    QTimer *m_beepTimer;  // 没有 Qt Multimedia 时，要放一段时间就每隔一会儿"嘀"一声
    int m_beepsLeft = 0;
};

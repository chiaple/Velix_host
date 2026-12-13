#pragma once

#include <QList>
#include <QString>

// 本地 UTF-8 SRT / WebVTT 文本轨，时间单位为毫秒。
class VideoSubtitles
{
public:
    bool load(const QString &path);
    QString textAt(qint64 ms) const;
    QString fileName() const { return m_fileName; }

private:
    struct Cue {
        qint64 start, end;
        QString text;
        qint64 latestEnd = 0;
    };
    QList<Cue> m_cues;
    QString m_fileName;
};

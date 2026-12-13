#pragma once

#include <QList>
#include <QString>

// SRT / WebVTT 文本轨，时间单位为毫秒。
class VideoSubtitles
{
public:
    static constexpr int maxBytes = 4 * 1024 * 1024;
    bool loadData(const QByteArray &data, const QString &name);
    bool load(const QString &path);
    QString errorString() const { return m_error; }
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
    QString m_error;
};

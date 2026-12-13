#include "ui/videosubtitles.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringConverter>
#include <algorithm>

bool VideoSubtitles::load(const QString &path)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = file.read(maxBytes + 1);
    return file.error() == QFileDevice::NoError && loadData(data, QFileInfo(path).fileName());
}

bool VideoSubtitles::loadData(const QByteArray &data, const QString &name)
{
    if (data.size() > maxBytes)
        return false;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString source = decoder(data);
    if (decoder.hasError())
        return false;
    source.replace("\r\n", "\n").replace('\r', '\n');
    const auto lines = QStringView(source).split('\n');
    static const QString stamp = QStringLiteral(R"((?:(\d{1,6}):)?([0-5]\d):([0-5]\d)[,.](\d{3}))");
    static const QRegularExpression timing(QStringLiteral(R"(^%1[ \t]+-->[ \t]+%1(?:[ \t].*)?$)").arg(stamp));
    static const QRegularExpression tags(QStringLiteral(R"(</?(?:b|i|u|c|v|lang|ruby|rt|font)(?:[ .][^>]*)?>|<[\d:.]+>)"),
                                         QRegularExpression::CaseInsensitiveOption);
    QList<Cue> cues;
    for (int i = 0; i < lines.size();) {
        if (lines[i].trimmed().isEmpty()) {
            ++i;
            continue;
        }
        const int first = i;
        while (i < lines.size() && !lines[i].trimmed().isEmpty())
            ++i;
        if (lines[first].startsWith(u"NOTE ") || lines[first] == u"NOTE")
            continue;
        int line = first;
        if (!lines[line].contains(u"-->"))
            ++line; // SRT 序号或 WebVTT 提示标识
        if (line + 1 >= i)
            continue;
        const auto match = timing.matchView(lines[line].trimmed());
        if (!match.hasMatch())
            continue;
        const auto time = [&](int n) {
            return ((match.capturedView(n).toLongLong() * 60 + match.capturedView(n + 1).toInt()) * 60
                    + match.capturedView(n + 2).toInt()) * 1000 + match.capturedView(n + 3).toInt();
        };
        const qint64 start = time(1), end = time(5);
        if (end <= start)
            continue;
        QStringList text;
        while (++line < i)
            text.append(lines[line].toString());
        QString caption = text.join('\n');
        caption.remove(tags).replace("&lt;", "<").replace("&gt;", ">").replace("&nbsp;", " ").replace("&amp;", "&");
        if (!caption.trimmed().isEmpty())
            cues.append({start, end, caption});
    }
    if (cues.isEmpty())
        return false; // 加载失败时保留正在显示的字幕
    std::stable_sort(cues.begin(), cues.end(), [](const Cue &a, const Cue &b) { return a.start < b.start; });
    qint64 latest = 0;
    for (auto &cue : cues) {
        latest = qMax(latest, cue.end);
        cue.latestEnd = latest;
    }
    m_cues = std::move(cues);
    m_fileName = name;
    return true;
}

QString VideoSubtitles::textAt(qint64 ms) const
{
    auto it = std::upper_bound(m_cues.cbegin(), m_cues.cend(), ms,
                               [](qint64 t, const Cue &cue) { return t < cue.start; });
    QStringList active;
    while (it != m_cues.cbegin()) {
        --it;
        if (it->latestEnd <= ms)
            break;
        if (ms < it->end)
            active.prepend(it->text);
    }
    return active.join('\n');
}

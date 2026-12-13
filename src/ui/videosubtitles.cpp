#include "ui/videosubtitles.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringConverter>
#include <algorithm>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#elif defined(Q_OS_UNIX) && !defined(Q_OS_WASM)
#include <iconv.h>
#endif

namespace {
// 部分平台的 Qt 没有 ICU 转码器，使用系统自带的 GB18030（兼容 GBK、GB2312）。
QString decodeChinese(const QByteArray &data)
{
#ifdef Q_OS_WIN
    const int length = MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, data.constData(), int(data.size()), nullptr, 0);
    if (length <= 0)
        return {};
    QString text(length, Qt::Uninitialized);
    if (MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, data.constData(), int(data.size()),
                            reinterpret_cast<wchar_t *>(text.data()), length) != length)
        return {};
    return text;
#elif defined(Q_OS_UNIX) && !defined(Q_OS_WASM)
    iconv_t codec = iconv_open("UTF-8", "GB18030");
    if (codec == (iconv_t)-1)
        return {};
    QByteArray utf8(data.size() * 3, Qt::Uninitialized);
    char *src = const_cast<char *>(data.constData());
    char *dst = utf8.data();
    size_t left = size_t(data.size()), space = size_t(utf8.size());
    const auto result = iconv(codec, &src, &left, &dst, &space);
    iconv_close(codec);
    if (result == size_t(-1) || left)
        return {};
    return QString::fromUtf8(utf8.constData(), utf8.size() - qsizetype(space));
#else
    QStringDecoder decoder("GB18030", QStringConverter::Flag::Stateless);
    if (!decoder.isValid())
        return {};
    const QString text = decoder(data);
    return decoder.hasError() ? QString() : text;
#endif
}
}

bool VideoSubtitles::load(const QString &path)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) {
        m_error = QCoreApplication::translate("VideoTile", "无法打开字幕文件，请检查路径和权限");
        return false;
    }
    const QByteArray data = file.read(maxBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        m_error = file.errorString();
        return false;
    }
    return loadData(data, QFileInfo(path).fileName());
}

bool VideoSubtitles::loadData(const QByteArray &data, const QString &name)
{
    m_error.clear();
    if (data.isEmpty() || data.size() > maxBytes) {
        m_error = data.isEmpty() ? QCoreApplication::translate("VideoTile", "字幕文件为空")
                                 : QCoreApplication::translate("VideoTile", "字幕文件超过 4 MB");
        return false;
    }
    const auto bom = QStringConverter::encodingForData(data);
    QStringDecoder decoder(bom.value_or(QStringDecoder::Utf8), QStringConverter::Flag::Stateless);
    QString source = decoder(data);
    if (decoder.hasError()) {
        source = bom ? QString() : decodeChinese(data);
        if (source.isEmpty()) {
            m_error = QCoreApplication::translate("VideoTile", "无法识别字幕编码，请尝试转为 UTF-8");
            return false;
        }
    }
    source.replace("\r\n", "\n").replace('\r', '\n');
    const auto lines = QStringView(source).split('\n');
    static const QString stamp = QStringLiteral(R"((?:(\d{1,6}):)?([0-5]\d):([0-5]\d)[,.](\d{3}))");
    static const QRegularExpression timing(QStringLiteral(R"(^%1[ \t]*-->[ \t]*%1(?:[ \t].*)?$)").arg(stamp));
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
    if (cues.isEmpty()) {
        m_error = QCoreApplication::translate("VideoTile", "未找到有效的 SRT 或 WebVTT 字幕时间轴和正文");
        return false; // 加载失败时保留正在显示的字幕
    }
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

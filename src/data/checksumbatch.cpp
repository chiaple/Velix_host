#include "data/checksumbatch.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>

namespace {

QString csvField(QString text)
{
    if (text.contains(QLatin1Char(',')) || text.contains(QLatin1Char('"')) || text.contains(QLatin1Char('\n'))) {
        text.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + text + QLatin1Char('"');
    }
    return text;
}

}  // namespace

ChecksumBatch::ChecksumBatch(QObject *parent) : QObject(parent)
{
    m_pool.setMaxThreadCount(1);
}

ChecksumBatch::~ChecksumBatch()
{
    if (m_cancel)
        m_cancel->store(true);
    m_pool.waitForDone();
}

void ChecksumBatch::setSettings(const Checksum::Settings &settings)
{
    const bool recompute = settings.effectiveSpec() != m_settings.effectiveSpec() || settings.range != m_settings.range;
    m_settings = settings;
    if (recompute) {
        restart();
    } else {
        for (int i = 0; i < count(); ++i)
            emit itemChanged(i);
    }
}

void ChecksumBatch::restart()
{
    stop();
    for (Item &item : m_items) {
        item.computed = false;
        item.result = {};
        item.done = item.total = 0;
        if (!item.path.isEmpty())
            item.error.clear();
    }
    emit itemsChanged();
    start();
}

ChecksumBatch::Status ChecksumBatch::status(int index) const
{
    const Item &item = m_items.at(index);
    if (!item.error.isEmpty())
        return Status::Error;
    if (index == m_running)
        return Status::Running;
    if (!item.computed)
        return Status::Pending;
    if (item.expected.trimmed().isEmpty())
        return Status::Done;
    quint64 expected = 0;
    if (!Checksum::parseValue(item.expected, m_settings.effectiveSpec(), m_settings.output, &expected))
        return Status::Invalid;
    return expected == item.result.value ? Status::Match : Status::Mismatch;
}

int ChecksumBatch::add(const QString &name, const QString &path, const QString &key, const QString &error)
{
    for (int i = 0; i < count(); ++i) {
        const Item &item = m_items.at(i);
        if ((!key.isEmpty() && item.key == key) || (key.isEmpty() && item.key.isEmpty() && !path.isEmpty() && item.path == path))
            return i;
    }
    Item item;
    item.key = key;
    item.name = name.isEmpty() ? QFileInfo(path).fileName() : name;
    item.path = path;
    item.error = path.isEmpty() && error.isEmpty() ? tr("文件不在本机") : error;
    m_items.append(item);
    emit itemsChanged();
    start();
    return count() - 1;
}

void ChecksumBatch::remove(int index)
{
    if (index < 0 || index >= count())
        return;
    const bool wasRunning = isRunning();
    stop();
    m_items.removeAt(index);
    emit itemsChanged();
    if (wasRunning)
        start();
}

void ChecksumBatch::clear()
{
    stop();
    m_items.clear();
    emit itemsChanged();
}

void ChecksumBatch::setExpected(int index, const QString &expected)
{
    if (index < 0 || index >= count() || m_items[index].expected == expected)
        return;
    m_items[index].expected = expected;
    emit itemChanged(index);
}

int ChecksumBatch::applyExpectedList(const QString &text)
{
    QStringList lines;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty() && !trimmed.startsWith(QLatin1Char('#')))
            lines << trimmed;
    }
    const auto clean = [](QString value) {
        static const QRegularExpression edges(QStringLiteral("^[\\s,;:=\\t*]+|[\\s,;:=\\t]+$"));
        return value.remove(edges).trimmed();
    };
    int filled = 0;
    QList<bool> used(count(), false);
    QStringList unmatched;
    for (const QString &line : std::as_const(lines)) {
        // 名字最长的先试(免得「app」先匹配上「app_v2」那一行)
        int best = -1;
        int bestLength = 0;
        QString value;
        for (int i = 0; i < count(); ++i) {
            for (const QString &name : {m_items.at(i).name, QFileInfo(m_items.at(i).path).fileName()}) {
                if (name.isEmpty() || name.size() <= bestLength)
                    continue;
                const int at = line.indexOf(name, 0, Qt::CaseInsensitive);
                if (at < 0)
                    continue;
                // 名字两边要是分隔符或行首行尾，不能是别的名字的一部分
                const bool left = at == 0 || !line.at(at - 1).isLetterOrNumber();
                const int end = at + int(name.size());
                const bool right = end == line.size() || !line.at(end).isLetterOrNumber();
                if (!left || !right)
                    continue;
                const QString rest = clean(line.left(at) + QLatin1Char(' ') + line.mid(end));
                if (rest.isEmpty())
                    continue;
                best = i;
                bestLength = int(name.size());
                value = rest;
            }
        }
        if (best >= 0) {
            setExpected(best, value);
            used[best] = true;
            ++filled;
        } else {
            unmatched << clean(line);
        }
    }
    // 只有值：行数跟文件数对得上就按顺序填
    if (filled == 0 && unmatched.size() == count()) {
        for (int i = 0; i < count(); ++i)
            setExpected(i, unmatched.at(i));
        filled = count();
    }
    return filled;
}

void ChecksumBatch::start()
{
    if (!isRunning())
        runNext();
}

void ChecksumBatch::stop()
{
    if (m_cancel)
        m_cancel->store(true);
    m_cancel.reset();
    ++m_generation;
    const int was = m_running;
    m_running = -1;
    if (was >= 0 && was < count()) {
        m_items[was].done = m_items[was].total = 0;
        emit itemChanged(was);
    }
    if (was >= 0)
        emit runningChanged(false);
}

int ChecksumBatch::finishedCount() const
{
    int finished = 0;
    for (const Item &item : m_items) {
        if (item.computed || !item.error.isEmpty())
            ++finished;
    }
    return finished;
}

void ChecksumBatch::runNext()
{
    int next = -1;
    for (int i = 0; i < count(); ++i) {
        if (!m_items.at(i).computed && m_items.at(i).error.isEmpty()) {
            next = i;
            break;
        }
    }
    const bool wasRunning = isRunning();
    if (next < 0) {
        m_running = -1;
        if (wasRunning)
            emit runningChanged(false);
        return;
    }
    m_running = next;
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const quint64 generation = ++m_generation;
    const auto cancel = m_cancel;
    const QString path = m_items.at(next).path;
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    const Checksum::ByteRange range = m_settings.range;
    emit itemChanged(next);
    if (!wasRunning)
        emit runningChanged(true);
    m_pool.start([this, generation, next, cancel, path, spec, range] {
        QElapsedTimer sinceReport;
        sinceReport.start();
        Checksum::Result result;
        QString error;
        const bool ok = Checksum::computeFile(path, spec, range, &result, &error, [&](qint64 done, qint64 total) {
            if (cancel->load())
                return false;
            if (sinceReport.elapsed() >= 100) {  // 进度最多 10 次 / 秒
                sinceReport.restart();
                QMetaObject::invokeMethod(this, [=] { progressItem(generation, next, done, total); }, Qt::QueuedConnection);
            }
            return true;
        });
        if (cancel->load())
            return;
        QMetaObject::invokeMethod(this, [=] { finishItem(generation, next, ok, result, error); }, Qt::QueuedConnection);
    });
}

void ChecksumBatch::progressItem(quint64 generation, int index, qint64 done, qint64 total)
{
    if (generation != m_generation || index >= count())
        return;
    m_items[index].done = done;
    m_items[index].total = total;
    emit itemChanged(index);
}

void ChecksumBatch::finishItem(quint64 generation, int index, bool ok, const Checksum::Result &result, const QString &error)
{
    if (generation != m_generation || index >= count())
        return;
    Item &item = m_items[index];
    item.computed = ok;
    item.result = result;
    item.error = ok ? QString() : error;
    item.done = item.total = 0;
    m_running = -1;
    emit itemChanged(index);
    m_running = index;  // 让 runNext 知道刚才在跑，接着跑下一个时不重复发 runningChanged
    runNext();
}

QString ChecksumBatch::statusText(Status status)
{
    switch (status) {
    case Status::Pending:
        return tr("等待计算");
    case Status::Running:
        return tr("正在计算");
    case Status::Done:
        return tr("已完成");
    case Status::Match:
        return tr("一致");
    case Status::Mismatch:
        return tr("不一致");
    case Status::Invalid:
        return tr("期望值格式错误");
    case Status::Error:
        return tr("出错");
    }
    return {};
}

QString ChecksumBatch::toCsv() const
{
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    const QString model = m_settings.preset.isEmpty() ? tr("自定义") : m_settings.preset;
    Checksum::OutputFormat big;
    Checksum::OutputFormat little;
    little.bigEndian = false;
    Checksum::OutputFormat dec;
    dec.base = Checksum::OutputFormat::Base::Dec;
    QStringList rows{QStringList{tr("名称"), tr("路径"), tr("字节数"), tr("算法"), tr("校验值(高字节在前)"),
                                 tr("校验值(低字节在前)"), tr("十进制"), tr("期望值"), tr("比对结果")}
                         .join(QLatin1Char(','))};
    for (int i = 0; i < count(); ++i) {
        const Item &item = m_items.at(i);
        const Status s = status(i);
        QStringList fields{item.name, item.path};
        if (item.computed) {
            fields << QString::number(item.result.bytes) << model << Checksum::format(item.result.value, spec, big)
                   << Checksum::format(item.result.value, spec, little) << Checksum::format(item.result.value, spec, dec);
        } else {
            fields << QString() << model << QString() << QString() << QString();
        }
        fields << item.expected << (s == Status::Error ? item.error : statusText(s));
        for (QString &field : fields)
            field = csvField(field);
        rows << fields.join(QLatin1Char(','));
    }
    return rows.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString ChecksumBatch::toList() const
{
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    QStringList lines;
    lines << QStringLiteral("# %1").arg(m_settings.preset.isEmpty() ? tr("自定义") : m_settings.preset);
    for (const Item &item : m_items) {
        if (item.computed)
            lines << Checksum::format(item.result.value, spec, m_settings.output) + QStringLiteral("  ") + item.name;
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

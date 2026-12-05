#include "data/pagebridge.h"

#include <QJsonArray>
#include <QStringList>

#include <cmath>
#include <limits>

#include "data/channelstore.h"

namespace PageBridge {

bool isValidRelativePath(const QString &relPath)
{
    if (relPath.isEmpty() || relPath.startsWith(QLatin1Char('/')) || relPath.startsWith(QLatin1Char('\\')))
        return false;
    if (relPath.contains(QLatin1Char('\\')) || relPath.contains(QLatin1Char('\0')))
        return false;
    if (relPath.size() >= 2 && relPath.at(1) == QLatin1Char(':') && relPath.at(0).isLetter())
        return false;
    const QStringList parts = relPath.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            return false;
    }
    return true;
}


QJsonObject queryChannelRange(const ChannelStore *store,
                                             const QJsonValue &nameOrIndex,
                                             qint64 fromFrame,
                                             qint64 count,
                                             int targetPoints)
{
    auto emptyResult = []() {
        return QJsonObject{
            {QStringLiteral("index"), -1},
            {QStringLiteral("name"), QString()},
            {QStringLiteral("unit"), QString()},
            {QStringLiteral("totalFrames"), 0},
            {QStringLiteral("oldestFrame"), 0},
            {QStringLiteral("firstFrame"), 0},
            {QStringLiteral("lastFrame"), -1},
            {QStringLiteral("sampleCount"), 0},
            {QStringLiteral("decimated"), false},
            {QStringLiteral("frames"), QJsonArray()},
            {QStringLiteral("values"), QJsonArray()},
        };
    };

    if (!store || store->count() <= 0)
        return emptyResult();

    int idx = -1;
    if (nameOrIndex.isDouble()) {
        idx = nameOrIndex.toInt(-1);
    } else {
        const QString key = nameOrIndex.toString().trimmed();
        bool ok = false;
        const int parsed = key.toInt(&ok);
        idx = ok ? parsed : store->findChannel(key);
    }
    if (idx < 0 || idx >= store->count())
        return emptyResult();

    const auto &ch = store->channel(idx);
    const qint64 total = store->totalFrames();
    const qsizetype n = ch.samples.size();
    const qint64 oldest = total - qint64(n);

    if (count <= 0)
        count = qMin<qint64>(n, 5000);
    targetPoints = qBound(16, targetPoints, 4000);

    qint64 startFrame = 0;
    qint64 endFrame = 0;
    if (fromFrame < 0) {
        startFrame = qMax(oldest, total - count);
        endFrame = total;
    } else {
        startFrame = qMax(oldest, fromFrame);
        endFrame = qMin(total, startFrame + count);
    }
    const qint64 actualCount = qMax<qint64>(0, endFrame - startFrame);

    QJsonArray frames;
    QJsonArray values;
    bool decimated = false;

    if (actualCount > 0) {
        const qsizetype bufStart = qsizetype(startFrame - oldest);
        if (actualCount <= targetPoints) {
            qint64 i = 0;
            ch.samples.forEach(bufStart, qsizetype(actualCount), [&](float v) {
                frames.append(startFrame + i);
                if (std::isfinite(v))
                    values.append(double(v));
                else
                    values.append(QJsonValue::Null);
                ++i;
            });
        } else {
            decimated = true;
            const qint64 buckets = qMax<qint64>(1, targetPoints / 2);
            qint64 b = 0;
            qint64 bEnd = (actualCount * (b + 1)) / buckets;
            bool hasFinite = false;
            qint64 minIdx = -1;
            qint64 maxIdx = -1;
            float minVal = std::numeric_limits<float>::infinity();
            float maxVal = -std::numeric_limits<float>::infinity();
            qint64 bStart = 0;

            auto flushBucket = [&]() {
                if (!hasFinite) {
                    frames.append(startFrame + (bStart + bEnd) / 2);
                    values.append(QJsonValue::Null);
                } else if (minIdx == maxIdx) {
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                } else if (minIdx < maxIdx) {
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                    frames.append(startFrame + maxIdx);
                    values.append(double(maxVal));
                } else {
                    frames.append(startFrame + maxIdx);
                    values.append(double(maxVal));
                    frames.append(startFrame + minIdx);
                    values.append(double(minVal));
                }
            };

            qint64 i = 0;
            ch.samples.forEach(bufStart, qsizetype(actualCount), [&](float v) {
                if (i >= bEnd) {
                    flushBucket();
                    ++b;
                    bStart = bEnd;
                    bEnd = (actualCount * (b + 1)) / buckets;
                    hasFinite = false;
                    minIdx = -1;
                    maxIdx = -1;
                    minVal = std::numeric_limits<float>::infinity();
                    maxVal = -std::numeric_limits<float>::infinity();
                }
                if (std::isfinite(v)) {
                    if (!hasFinite || v < minVal) {
                        minVal = v;
                        minIdx = i;
                    }
                    if (!hasFinite || v > maxVal) {
                        maxVal = v;
                        maxIdx = i;
                    }
                    hasFinite = true;
                }
                ++i;
            });
            flushBucket();
        }
    }

    return QJsonObject{
        {QStringLiteral("index"), idx},
        {QStringLiteral("name"), ch.name},
        {QStringLiteral("unit"), ch.unit},
        {QStringLiteral("totalFrames"), total},
        {QStringLiteral("oldestFrame"), oldest},
        {QStringLiteral("firstFrame"), actualCount > 0 ? startFrame : 0},
        {QStringLiteral("lastFrame"), actualCount > 0 ? (endFrame - 1) : -1},
        {QStringLiteral("sampleCount"), actualCount},
        {QStringLiteral("decimated"), decimated},
        {QStringLiteral("frames"), frames},
        {QStringLiteral("values"), values},
    };
}

} // namespace PageBridge

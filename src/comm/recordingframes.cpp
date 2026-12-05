#include "comm/recordingframes.h"

#include <QCoreApplication>
#include <QJsonArray>

#include "comm/customprotocol.h"
#include "comm/pluginprotocol.h"
#include "comm/recording.h"
#include "data/pluginregistry.h"
#include "comm/streamdecoder.h"

namespace RecordingFrames {

QJsonObject protocolMetadata(const QString &protocolKey, const QJsonObject &customDefinition)
{
    QJsonObject json{{"protocol", protocolKey}};
    if (!customDefinition.isEmpty())
        json.insert("customProtocol", customDefinition);
    return json;
}

bool decode(const QString &path, Result *result, QString *error)
{
    *result = {};
    QList<Recording::Chunk> chunks;
    QJsonObject metadata;
    QString loadError;
    const bool complete = Recording::load(path, &chunks, &loadError, &metadata);
    if (!complete && chunks.isEmpty()) {
        if (error)
            *error = loadError;
        return false;
    }

    StreamDecoder decoder;
    const QString protocol = metadata.value("protocol").toString();
    const QJsonObject custom = metadata.value("customProtocol").toObject();
    if (!custom.isEmpty()) {
        QString definitionError;
        const CustomProtocolDefinition definition = CustomProtocolDefinition::fromJson(custom, &definitionError);
        if (definitionError.isEmpty()) {
            decoder.setCustomParser(definition.makeParser());
            decoder.setMode(StreamDecoder::Mode::Custom);
            result->channels = definition.channels();
        }
    } else if (protocol.startsWith(QLatin1String("plugin:")) && PluginRegistry::protocol(protocol.mid(7))) {
        auto parser = std::make_unique<PluginProtocolParser>(PluginRegistry::protocol(protocol.mid(7)));
        result->channels = parser->channels();
        decoder.setCustomParser(std::move(parser));
        decoder.setMode(StreamDecoder::Mode::Custom);
    } else if (protocol == QLatin1String("justfloat")) {
        decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    } else if (protocol == QLatin1String("text")) {
        decoder.setMode(StreamDecoder::Mode::TextOnly);
    }
    if (result->channels.isEmpty()) {
        for (const QJsonValue &value : metadata.value("channelMeta").toArray())
            result->channels.append({value.toObject().value("name").toString(), value.toObject().value("unit").toString()});
    }
    result->intervalUs = metadata.value("frameIntervalUs").toDouble(0.0);

    QObject::connect(&decoder, &StreamDecoder::framesDecoded, [result](const QList<QList<float>> &frames) {
        for (const QList<float> &frame : frames) {
            if (result->frames.size() >= kMaxFrames) {
                result->truncated = true;
                return;
            }
            result->frames.append(frame);
        }
    });
    bool deviceNamed = false;
    QObject::connect(&decoder, &StreamDecoder::channelInfoReceived, [result, &deviceNamed](const QList<ChannelMeta> &channels) {
        if (!deviceNamed) {  // 设备发的 #CH 比录制时记下的准；切模式又发一次的不管，按第一次的
            result->channels = channels;
            deviceNamed = true;
        }
    });
    QObject::connect(&decoder, &StreamDecoder::frameIntervalReceived, [result](double us) {
        if (us > 0.0)
            result->intervalUs = us;
    });
    for (const Recording::Chunk &chunk : std::as_const(chunks)) {
        decoder.feed(chunk.data);
        if (result->truncated)
            break;
    }

    if (result->frames.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("RecordingFrames", "录制里没有认得出的数据帧(只有文字，或者协议对不上)");
        return false;
    }
    qsizetype width = 0;
    for (const QList<float> &frame : std::as_const(result->frames))
        width = std::max(width, frame.size());
    while (result->channels.size() < width)
        result->channels.append({QStringLiteral("CH%1").arg(result->channels.size()), QString()});
    result->channels.resize(width);
    for (ChannelMeta &channel : result->channels) {
        if (channel.name.isEmpty())
            channel.name = QStringLiteral("CH%1").arg(&channel - result->channels.data());
    }
    return true;
}

} // namespace RecordingFrames

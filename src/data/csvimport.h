#pragma once

#include <QList>
#include <QString>

#include "comm/protocolparser.h"

class QIODevice;

namespace CsvImport {
struct Result {
    QList<ChannelMeta> channels;
    QList<QList<float>> frames;
    double intervalUs = 0.0;  // 没有时间列时由用户填写
    bool hasTime = false;
};

bool read(QIODevice *device, Result *result, QString *error);
}

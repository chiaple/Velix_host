#pragma once
#include <QByteArray>
#include <cmath>
#include <algorithm>
namespace AudioPipeline {
inline QByteArray motorFrame(quint8 seq, const QByteArray &samples)
{
    if (samples.size()!=40) return {};
    QByteArray data(1,char(seq));
    data += samples;
    quint16 crc=0xffff;
    for (unsigned char byte : data) {
        crc ^= quint16(byte)<<8;
        for (int i=0;i<8;i++)
            crc = crc & 0x8000 ? (crc<<1)^0x1021 : crc<<1;
    }
    data.append(char(crc>>8)).append(char(crc));
    return "PCM "+data.toHex().toUpper()+"\r\n";
}

// 48 kHz mono -> signed PCM. Preserve filter state across callbacks.
struct Converter {
    double low[4]={}, dc=0;
    int phase=0, divisor=6;
    bool highPass=true;
    QByteArray convert(const float *src,int count,float gain)
    {
        QByteArray out;
        out.reserve(count/6+1);
        for (int i=0;i<count;i++) {
            double v=std::isfinite(src[i]) ? std::clamp(src[i],-1.f,1.f) : 0;
            dc+=0.016*(v-dc);
            if (highPass) v-=dc;
            for (auto &z : low) { z+=(divisor==6 ? 0.43 : divisor==3 ? 0.68 : 1.0)*(v-z); v=z; }
            if (++phase==divisor) {
                phase=0;
                out.append(char(std::lround(std::clamp(v*gain,-1.,1.)*127)));
            }
        }
        return out;
    }
};
}

#pragma once
#include <QByteArray>
#include <cmath>
#include <array>
#include <vector>
#include <algorithm>
namespace AudioPipeline {
inline QByteArray checkedLine(const QByteArray &prefix, QByteArray data)
{
    quint16 crc=0xffff;
    for (unsigned char byte : data) {
        crc ^= quint16(byte)<<8;
        for (int i=0;i<8;i++)
            crc = crc & 0x8000 ? (crc<<1)^0x1021 : crc<<1;
    }
    data.append(char(crc>>8)).append(char(crc));
    return prefix+data.toHex().toUpper()+"\r\n";
}

inline QByteArray motorFrame(quint8 seq,const QByteArray &samples)
{
    if (samples.size()!=40) return {};
    return checkedLine("PCM ",QByteArray(1,char(seq))+samples);
}

inline QByteArray begin(const QByteArray &map)
{
    if (map.isEmpty()) return "PCM BEGIN\r\n";
    if (map.size()<2 || map.size()>8) return {};
    unsigned used=0;
    for (unsigned char axis:map) {
        if (axis>=8 || (used & (1U<<axis))) return {};
        used |= 1U<<axis;
    }
    return checkedLine("PCM MAP ",map);
}

// One serial write per 5 ms. Each line fits the existing 128-byte parser.
inline QByteArray group(quint8 seq,const QByteArray &map,const QByteArray &samples)
{
    if (map.isEmpty()) return motorFrame(seq,samples);
    if (samples.size()!=40*map.size() || begin(map).isEmpty()) return {};
    QByteArray result;
    for (int c=0;c<map.size();++c) {
        QByteArray payload(1,char(seq));
        payload.append(map[c]);
        for (int i=0;i<40;++i) payload.append(samples[i*map.size()+c]);
        result+=checkedLine("PCM X",payload);
    }
    return result;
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

// Independent channel histories, interleaved input and output.
struct Bank {
    std::array<Converter,8> filters{};
    QByteArray run(const QByteArray &raw,int channels,float gain,bool highPass,int divisor) {
        if (channels<1 || channels>8 || raw.size()%(4*channels)) return {};
        const int n=raw.size()/(4*channels);
        auto src=reinterpret_cast<const float*>(raw.constData());
        std::vector<float> lane(n);
        QByteArray out;
        for (int c=0;c<channels;++c) {
            auto &filter=filters[c];
            filter.highPass=highPass;
            filter.divisor=divisor;
            for (int i=0;i<n;++i) lane[i]=src[channels*i+c];
            auto pcm=filter.convert(lane.data(),n,gain);
            if (!c) out.resize(pcm.size()*channels);
            for (int i=0;i<pcm.size();++i) out[i*channels+c]=pcm[i];
        }
        return out;
    }
};
}

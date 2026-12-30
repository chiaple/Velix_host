#pragma once
#include <QByteArray>
#include <QString>
#include <QList>
#include <cmath>
#include <array>
#include <vector>
#include <algorithm>
namespace AudioPipeline {
// Status lines may span reads or share a read with binary telemetry and ACKs.
struct PlaybackStats {
    QByteArray buf;
    int received=-1, errors=0, buffered=0, backlog=0;
    void feed(const QByteArray &data) {
        buf+=data;
        for (;;) {
            auto i=buf.indexOf("#PCMR ");
            if (i<0) { buf=buf.right(5); return; }
            buf.remove(0,i);
            auto end=buf.indexOf("\r\n");
            if (end<0 && buf.size()<48) return;
            if (end<0 || end>=48) { buf.remove(0,1); continue; }
            auto f=buf.left(end).split(' ');
            buf.remove(0,end+2);
            if (f.size()!=5) continue;
            received=f[1].toInt(); errors=f[2].toInt();
            buffered=f[3].toInt(); backlog=f[4].toInt();
        }
    }
    QString summary(unsigned sent,unsigned failed) const {
        return QStringLiteral("发 %1 组 · 收 %2 组 · 发送错误 %3 · 接收异常 %4 · 缓冲 %5 ms · DMA 峰值 %6 B")
            .arg(sent).arg(received<0 ? QStringLiteral("—") : QString::number(received))
            .arg(failed).arg(errors).arg(buffered/8).arg(backlog);
    }
};

struct PlaybackStatus {
    QByteArray buffer;
    QString feed(const QByteArray &data)
    {
        buffer+=data;
        for (;;) {
            auto start=buffer.indexOf("#PCM ");
            if (start<0) { buffer=buffer.right(4); return {}; }
            buffer.remove(0,start);
            auto end=buffer.indexOf("\r\n");
            if (end<0 && buffer.size()<56) return {};
            if (end<0 || end>=56) { buffer.remove(0,1); continue; }
            auto fields=buffer.left(end).split(' ');
            buffer.remove(0,end+2);
            if (fields.size()!=4) continue;
            bool a,b;
            auto ma=fields[2].toUInt(&a), ms=fields[3].toUInt(&b);
            if (!a || !b || ms>30000) continue;
            static const struct { const char *key; const char *text; } messages[]={
                {"END","试播结束"},{"STOP","停止指令"},{"FAULT","电机故障"},
                {"VIEW","切换电机"},{"CURRENT","相电流达到保护阈值"},
                {"SAMPLE","电流采样无效"},{"STATE","播放条件已改变"},
                {"EMPTY","音频缓冲耗尽"},{"PACKET","音频包校验、顺序或容量异常"},
                {"SYNC","电机同步异常"},{"STREAM","音频断流或首包超时"},
                {"LIMIT","达到试播时限"},{"BUSY","设备正在播放"},
                {"NOTREADY","设备未就绪，请检查停机、故障及声道映射"},
                {"COOL","设备冷却中"}
            };
            for (const auto &m:messages) if (fields[1]==m.key) {
                QString reason=QString::fromUtf8(m.text);
                if (ms) reason+=QStringLiteral("，还需 %1 秒").arg((ms+999)/1000);
                if (fields[1]!="BUSY" && fields[1]!="NOTREADY")
                    reason+=QStringLiteral(" · 峰值 %1 A").arg(ma/1000.,0,'f',3);
                return reason;
            }
        }
    }
};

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
    double low[4]={}, dc=0, env=0;
    int phase=0, divisor=6;
    bool highPass=true, boost=false;
    QByteArray convert(const float *src,int count,float gain)
    {
        QByteArray out;
        out.reserve(count/6+1);
        for (int i=0;i<count;i++) {
            double v=std::isfinite(src[i]) ? std::clamp(src[i],-1.f,1.f) : 0;
            dc+=(boost ? 0.038 : 0.016)*(v-dc);
            if (highPass) v-=dc;
            for (auto &z : low) { z+=(divisor==6 ? 0.46 : divisor==3 ? 0.68 : 1.0)*(v-z); v=z; }
            if (++phase==divisor) {
                phase=0;
                double outSample=v*gain;
                if (boost) {
                    double a=std::abs(v);
                    env+=(a>env ? 0.05 : 0.0008)*(a-env);
                    double agc=std::clamp(0.65/std::max(env,0.03),1.0,6.0);
                    outSample=std::tanh(v*gain*agc*1.6);
                }
                out.append(char(std::lround(std::clamp(outSample,-1.,1.)*127)));
            }
        }
        return out;
    }
};

// Independent channel histories, interleaved input and output.
struct Bank {
    std::array<Converter,8> filters{};
    QByteArray run(const QByteArray &raw,int channels,float gain,bool highPass,int divisor,bool boost=false) {
        if (channels<1 || channels>8 || raw.size()%(4*channels)) return {};
        const int n=raw.size()/(4*channels);
        auto src=reinterpret_cast<const float*>(raw.constData());
        std::vector<float> lane(n);
        QByteArray out;
        for (int c=0;c<channels;++c) {
            auto &filter=filters[c];
            filter.highPass=highPass;
            filter.divisor=divisor;
            filter.boost=boost;
            for (int i=0;i<n;++i) lane[i]=src[channels*i+c];
            auto pcm=filter.convert(lane.data(),n,gain);
            if (!c) out.resize(pcm.size()*channels);
            for (int i=0;i<pcm.size();++i) out[i*channels+c]=pcm[i];
        }
        return out;
    }
};

inline float demoMelodySample(qint64 sampleIndex, int channel = 0)
{
    struct Note { float hz; int units; };
    static constexpr float C5 = 523.25f, D5 = 587.33f, E5 = 659.25f, F5 = 698.46f, G5 = 783.99f;
    static constexpr Note score[] = {
        {E5,2}, {E5,2}, {F5,2}, {G5,2}, {G5,2}, {F5,2}, {E5,2}, {D5,2},
        {C5,2}, {C5,2}, {D5,2}, {E5,2}, {E5,3}, {D5,1}, {D5,4},
        {E5,2}, {E5,2}, {F5,2}, {G5,2}, {G5,2}, {F5,2}, {E5,2}, {D5,2},
        {C5,2}, {C5,2}, {D5,2}, {E5,2}, {D5,3}, {C5,1}, {C5,4},
    };
    static constexpr int unitSamples = 6720; // 140 ms at 48 kHz
    static constexpr int totalSamples = 64 * unitSamples; // 8.96 s loop
    qint64 pos = ((sampleIndex % totalSamples) + totalSamples) % totalSamples;

    qint64 start = 0;
    for (const auto &note : score) {
        const qint64 len = qint64(note.units) * unitSamples;
        if (pos < start + len) {
            const qint64 local = pos - start;
            const qint64 gap = 720; // 15 ms trailing silence
            if (local >= len - gap) return 0.f;
            const qint64 activeLen = len - gap;
            const qint64 attack = 480;   // 10 ms
            const qint64 release = 1680; // 35 ms
            float env = 1.f;
            if (local < attack) env = float(local) / float(attack);
            else if (activeLen - local < release) env = float(activeLen - local) / float(release);
            const double scale = channel > 0 ? (1.0 + 0.25 * (channel % 4)) : 1.0;
            const double phase = 6.283185307179586 * double(note.hz) * scale * double(local) / 48000.0;
            return env * float(0.75 * std::sin(phase) + 0.20 * std::sin(2.0 * phase));
        }
        start += len;
    }
    return 0.f;
}
}

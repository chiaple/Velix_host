#include "ui/audiopipeline.h"
#include "ui/demovoice.h"
#include <cstdio>
#ifdef Q_OS_MACOS
#include "ui/macaudiofile.h"
#elif defined(Q_OS_WIN)
#include "ui/winaudiofile.h"
#endif
#include <QTemporaryDir>
#include <QDataStream>

int main(int argc, char **argv)
{
    AudioPipeline::PlaybackStats stats;
    stats.feed(QByteArray(99,0)+"#PCM");
    stats.feed("R 8 0 320 276\r\n");
    if (stats.received!=8 || stats.buffered!=320 || stats.backlog!=276) return 34;
    AudioPipeline::PlaybackStatus report;
    if (!report.feed(QByteArray(200,0)+"#PC").isEmpty()) return 30;
    if (!report.feed("M CURRENT 2170 0\r").isEmpty()) return 31;
    if (!report.feed("\n").contains("2.170 A")) return 32;
    if (!report.feed("#PCM COOL 2170 12501\r\n#VAL PCM=0\r\n").contains("13 ")) return 33;
    QTemporaryDir dir;
    QFile f(dir.filePath("sample.wav"));
    if (!f.open(QIODevice::WriteOnly)) return 5;
    QDataStream out(&f);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);
    out << quint32(36+88200*4);
    out.writeRawData("WAVEfmt ",8);
    out << quint32(16) << quint16(1) << quint16(2) << quint32(44100)
        << quint32(176400) << quint16(4) << quint16(16);
    out.writeRawData("data",4);
    out << quint32(88200*4);
    for (int i=0;i<88200;i++) out << qint16(i<44100?0:16384) << qint16(0);
    f.close();
    auto mono=decodeAudioFile(f.fileName(),1,1);
    if (mono.size()<47000*4 || mono.size()>48000*4) return 6;
    if (std::abs(reinterpret_cast<const float*>(mono.constData())[24000]-0.25f)>0.01f) return 7;
    auto stereo=decodeAudioFile(f.fileName(),1,1,2);
    if (stereo.size()!=2*mono.size() || !decodeAudioFile(f.fileName(),1,1,3).isEmpty()) return 8;
    auto sample=reinterpret_cast<const float*>(stereo.constData());
    if (std::abs(sample[48000]-0.5f)>0.01f || sample[48001]!=0) return 9;
    if (!AudioPipeline::begin(QByteArray(2,0)).isEmpty() ||
        !AudioPipeline::begin(QByteArray::fromHex("0108")).isEmpty()) return 10;
    for (int n=2;n<=8;++n) {
        QByteArray map,raw;
        for (int i=0;i<n;++i) map.append(char(n-1-i));
        for (int i=0;i<240;++i) for (int c=0;c<n;++c) {
            float v=c==0 ? 0.5f : 0.f;
            raw.append(reinterpret_cast<const char*>(&v),4);
        }
        AudioPipeline::Bank bank;
        auto block=bank.run(raw,n,1,false,6);
        if (block.size()!=n*40 || block[0]==0) return 11;
        for (int i=0;i<block.size();++i) if (i%n && block[i]) return 12;
        if (argc==3 && QByteArray(argv[1])=="--multi" && QByteArray(argv[2]).toInt()==n) {
            auto stream=AudioPipeline::begin(map);
            for (int j=0;j<20;++j) {
                for (int i=0;i<40;++i) for (int c=0;c<n;++c)
                    block[i*n+c]=char((i%2 ? 1 : -1)*(c+1)*10);
                stream+=AudioPipeline::group(j,map,block);
            }
            fwrite(stream.constData(),1,stream.size(),stdout);
        }
    }
    float sine[4800];
    for (int i=0;i<4800;i++) sine[i]=std::sin(6.283185307*440*i/48000);
    for (int divisor : {1,3,6}) {
        AudioPipeline::Converter c;
        c.divisor=divisor;
        auto audio=c.convert(sine,4800,0.5f);
        if (audio.size()!=4800/divisor) return 1;
        for (char v:audio) if (std::abs(int(qint8(v)))>75) return 2;
        AudioPipeline::Converter d;
        d.divisor=divisor;
        auto split=d.convert(sine,177,0.5f);
        split+=d.convert(sine+177,4623,0.5f);
        if (split!=audio) return 3;
        if (divisor==6) for (int i=0;i<20;i++) {
            auto frame=AudioPipeline::motorFrame(i,audio.mid(i*40,40));
            if (frame.size()!=92) return 4;
            if (argc==2 && QByteArray(argv[1])=="--frames") fwrite(frame.constData(),1,frame.size(),stdout);
        }
    }
    float melodyPeak=0.f;
    for (qint64 i=0;i<48000*9;i+=17) {
        float s=AudioPipeline::demoMelodySample(i,0);
        if (!std::isfinite(s) || s<-1.f || s>1.f) return 35;
        melodyPeak=std::max(melodyPeak,std::abs(s));
    }
    if (melodyPeak<0.5f) return 36;
    float voicePeak=0.f;
    for (qint64 i=0;i<48000*8;i+=19) {
        float s=AudioPipeline::demoVoiceSample(i);
        if (!std::isfinite(s) || s<-1.f || s>1.f) return 37;
        voicePeak=std::max(voicePeak,std::abs(s));
    }
    if (voicePeak<0.5f) return 38;
    float quiet[4800];
    for (int i=0;i<4800;i++) quiet[i]=0.1f*std::sin(6.283185307*1000*i/48000);
    AudioPipeline::Converter boosted;
    boosted.boost=true;
    auto loudOut=boosted.convert(quiet,4800,0.8f);
    int loudPeak=0;
    for (char v:loudOut) loudPeak=std::max(loudPeak,std::abs(int(qint8(v))));
    if (loudPeak<50) return 39;
    return 0;
}

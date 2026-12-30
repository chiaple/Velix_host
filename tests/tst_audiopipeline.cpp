#include "ui/audiopipeline.h"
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
    return 0;
}

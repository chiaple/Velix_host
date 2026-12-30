#pragma once
#include <AudioToolbox/AudioToolbox.h>
#include <QFile>
#include <vector>

// Decode a bounded excerpt before opening the serial session. No system capture.
inline QByteArray decodeAudioFile(const QString &path, int seconds, int offset)
{
    auto name=QFile::encodeName(path);
    auto url=CFURLCreateFromFileSystemRepresentation(nullptr,
        reinterpret_cast<const UInt8*>(name.constData()),name.size(),false);
    if (!url) return {};
    ExtAudioFileRef file=nullptr;
    auto result=ExtAudioFileOpenURL(url,&file);
    CFRelease(url);
    if (result) return {};
    struct Close { ExtAudioFileRef f; ~Close(){ExtAudioFileDispose(f);} } close{file};
    AudioStreamBasicDescription src{};
    UInt32 size=sizeof(src);
    if (ExtAudioFileGetProperty(file,kExtAudioFileProperty_FileDataFormat,&size,&src)
        || src.mChannelsPerFrame<1 || src.mChannelsPerFrame>2) return {};
    UInt32 channels=src.mChannelsPerFrame;
    AudioStreamBasicDescription fmt={48000,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked,
        channels*4,1,channels*4,channels,32,0};
    if (ExtAudioFileSetProperty(file,kExtAudioFileProperty_ClientDataFormat,sizeof(fmt),&fmt)) return {};
    if (offset && ExtAudioFileSeek(file,SInt64(offset*src.mSampleRate))) return {};
    std::vector<float> buf(4096*channels);
    QByteArray out;
    int remaining=48000*seconds;
    while (remaining>0) {
        UInt32 count=qMin(4096,remaining);
        AudioBufferList list={1,{{channels,count*channels*4,buf.data()}}};
        if (ExtAudioFileRead(file,&count,&list)) return {};
        if (!count) break;
        if (channels==2) for (UInt32 i=0;i<count;i++) buf[i]=(buf[i*2]+buf[i*2+1])*0.5f;
        out.append(reinterpret_cast<const char*>(buf.data()),count*4);
        remaining-=count;
    }
    return out;
}

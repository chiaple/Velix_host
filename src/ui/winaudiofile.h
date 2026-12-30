#pragma once

#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cmath>
#include <vector>

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>

// 使用 Windows Media Foundation 解码本地音频文件的指定片段为 48 kHz 交错 float32。
inline QByteArray decodeAudioFile(const QString &path, int seconds, int offset, int outputs=1)
{
    if (path.isEmpty() || seconds <= 0 || offset < 0)
        return {};

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInit = (comHr == S_OK || comHr == S_FALSE);
    struct ComGuard {
        bool active;
        ~ComGuard()
        {
            if (active)
                CoUninitialize();
        }
    } comGuard{comInit};
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE)
        return {};

    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
        return {};
    struct MfGuard {
        ~MfGuard() { MFShutdown(); }
    } mfGuard;

    struct UnknownGuard {
        IUnknown *ptr = nullptr;
        ~UnknownGuard()
        {
            if (ptr)
                ptr->Release();
        }
    };

    IMFSourceReader *reader = nullptr;
    const std::wstring widePath = path.toStdWString();
    if (FAILED(MFCreateSourceReaderFromURL(widePath.c_str(), nullptr, &reader)) || !reader)
        return {};
    UnknownGuard readerGuard{reader};

    // 只启用第一条音频流
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (FAILED(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE)))
        return {};

    // 检查源文件声道数（仅支持单声道或立体声，与 macOS 端保持一致）
    IMFMediaType *nativeType = nullptr;
    if (FAILED(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &nativeType))
        || !nativeType) {
        return {};
    }
    UnknownGuard nativeGuard{nativeType};

    UINT32 nativeChannels = 0;
    if (FAILED(nativeType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &nativeChannels))
        || nativeChannels < 1 || nativeChannels > 8 || outputs<1 || (outputs>1 && nativeChannels!=UINT32(outputs))) {
        return {};
    }

    // 请求输出未压缩 32 位浮点 PCM（保持原生采样率与声道数，由下方重采样至 48 kHz 交错）
    IMFMediaType *partialType = nullptr;
    if (FAILED(MFCreateMediaType(&partialType)) || !partialType)
        return {};
    UnknownGuard partialGuard{partialType};

    if (FAILED(partialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio))
        || FAILED(partialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float))) {
        return {};
    }
    if (FAILED(reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                           nullptr, partialType))) {
        return {};
    }

    IMFMediaType *actualType = nullptr;
    if (FAILED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actualType))
        || !actualType) {
        return {};
    }
    UnknownGuard actualGuard{actualType};

    UINT32 channels = 0;
    UINT32 sampleRate = 0;
    UINT32 bitsPerSample = 0;
    if (FAILED(actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels))
        || FAILED(actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate))
        || FAILED(actualType->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bitsPerSample))
        || channels < 1 || channels != nativeChannels || sampleRate == 0 || bitsPerSample != 32) {
        return {};
    }

    // 跳转到指定起始秒数（100 纳秒单位）
    if (offset > 0) {
        PROPVARIANT pos;
        PropVariantInit(&pos);
        pos.vt = VT_I8;
        pos.hVal.QuadPart = static_cast<LONGLONG>(offset) * 10000000LL;
        const HRESULT seekHr = reader->SetCurrentPosition(GUID_NULL, pos);
        PropVariantClear(&pos);
        if (FAILED(seekHr))
            return {};
    }

    // 按所选声道读取 float32，再线性重采样至 48 kHz
    const qint64 maxOutFrames = static_cast<qint64>(48000) * seconds;
    const double step = static_cast<double>(sampleRate) / 48000.0;
    const qint64 maxSrcFrames = static_cast<qint64>(std::ceil(maxOutFrames * step)) + 2;

    std::vector<float> sourcePcm;
    sourcePcm.reserve(static_cast<size_t>(std::min<qint64>(maxSrcFrames, 48000LL * 65)));

    while (static_cast<qint64>(sourcePcm.size()) < maxSrcFrames*outputs) {
        DWORD flags = 0;
        IMFSample *sample = nullptr;
        const HRESULT hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                              0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr))
            return {};
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (sample)
                sample->Release();
            break;
        }
        if (!sample)
            continue;
        UnknownGuard sampleGuard{sample};

        IMFMediaBuffer *buffer = nullptr;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer)
            continue;
        UnknownGuard bufferGuard{buffer};

        BYTE *data = nullptr;
        DWORD maxLen = 0;
        DWORD curLen = 0;
        if (FAILED(buffer->Lock(&data, &maxLen, &curLen)) || !data)
            continue;

        const size_t totalFloats = curLen / sizeof(float);
        const size_t frameCount = totalFloats / channels;
        const auto *floats = reinterpret_cast<const float *>(data);
        for (size_t i = 0; i < frameCount && static_cast<qint64>(sourcePcm.size()) < maxSrcFrames*outputs; ++i) {
            if (outputs==1) {
                float sum=0;
                for (UINT32 c=0;c<channels;++c) sum+=floats[i*channels+c];
                sourcePcm.push_back(sum/channels);
            } else {
                sourcePcm.insert(sourcePcm.end(), floats+i*channels, floats+(i+1)*channels);
            }
        }
        buffer->Unlock();
    }

    if (sourcePcm.empty())
        return {};

    QByteArray out;
    if (sampleRate == 48000) {
        const qint64 count = std::min<qint64>(static_cast<qint64>(sourcePcm.size()), maxOutFrames*outputs);
        out.resize(static_cast<int>(count * static_cast<qint64>(sizeof(float))));
        std::copy_n(reinterpret_cast<const char *>(sourcePcm.data()), out.size(), out.data());
        return out;
    }

    const qint64 availOut = std::min<qint64>(
        maxOutFrames,
        static_cast<qint64>(std::floor((static_cast<double>(sourcePcm.size()/outputs) - 1.0) / step)) + 1);
    if (availOut <= 0)
        return {};

    out.resize(static_cast<int>(availOut * outputs * static_cast<qint64>(sizeof(float))));
    auto *dst = reinterpret_cast<float *>(out.data());
    const size_t srcLast = sourcePcm.size()/outputs - 1;
    for (qint64 i = 0; i < availOut; ++i) {
        const double pos = static_cast<double>(i) * step;
        const auto idx = static_cast<size_t>(pos);
        const double frac = pos - static_cast<double>(idx);
        for (int c=0;c<outputs;++c) {
            const float s0=sourcePcm[std::min(idx,srcLast)*outputs+c];
            const float s1=sourcePcm[std::min(idx+1,srcLast)*outputs+c];
            dst[i*outputs+c]=static_cast<float>(s0+(s1-s0)*frac);
        }
    }
    return out;
}

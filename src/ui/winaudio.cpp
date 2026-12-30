#include "ui/winaudio.h"
#include "ui/winaudiofile.h"
#include "ui/audiopipeline.h"
#include "comm/serialsource.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDataStream>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <windows.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

namespace {

constexpr GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

// 采集线程不触碰任何 Qt 控件；队列长度有上限，防止界面卡顿时内存无限增长。
struct AudioQueue {
    std::mutex lock;
    QByteArray floats;
    QString error;
    bool closed = false;
    void fail(const QString &msg)
    {
        std::lock_guard guard(lock);
        if (error.isEmpty())
            error = msg;
    }
};
using QueuePtr = std::shared_ptr<AudioQueue>;

struct ComPtrGuard {
    IUnknown *ptr = nullptr;
    ~ComPtrGuard()
    {
        if (ptr)
            ptr->Release();
    }
};

struct CoTaskMemGuard {
    void *ptr = nullptr;
    ~CoTaskMemGuard()
    {
        if (ptr)
            CoTaskMemFree(ptr);
    }
};

struct WasapiCapture {
    QueuePtr queue;
    std::atomic<bool> stopFlag{false};
    HANDLE stopEvent = nullptr;
    std::thread worker;

    explicit WasapiCapture(QueuePtr q)
        : queue(std::move(q))
        , stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
        worker = std::thread([this] { run(); });
    }

    ~WasapiCapture() { stop(); }

    void stop()
    {
        stopFlag.store(true);
        if (stopEvent)
            SetEvent(stopEvent);
        if (worker.joinable())
            worker.join();
        if (stopEvent) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
    }

    void run()
    {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool comInit = (comHr == S_OK || comHr == S_FALSE);
        struct ComUninit {
            bool active;
            ~ComUninit()
            {
                if (active)
                    CoUninitialize();
            }
        } comUninit{comInit};
        if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
            queue->fail(QStringLiteral("无法初始化 Windows 音频组件"));
            return;
        }

        IMMDeviceEnumerator *enumerator = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator)))
            || !enumerator) {
            queue->fail(QStringLiteral("无法访问系统音频设备列表"));
            return;
        }
        ComPtrGuard enumGuard{enumerator};

        IMMDevice *device = nullptr;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
            queue->fail(QStringLiteral("未找到默认系统播放设备"));
            return;
        }
        ComPtrGuard devGuard{device};

        IAudioClient *client = nullptr;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void **>(&client)))
            || !client) {
            queue->fail(QStringLiteral("无法打开系统音频流"));
            return;
        }
        ComPtrGuard clientGuard{client};

        WAVEFORMATEX *mixFmt = nullptr;
        if (FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
            queue->fail(QStringLiteral("无法读取系统声音格式"));
            return;
        }
        CoTaskMemGuard fmtGuard{mixFmt};

        bool isFloat = false;
        bool isPcm16 = false;
        if (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && mixFmt->wBitsPerSample == 32) {
            isFloat = true;
        } else if (mixFmt->wFormatTag == WAVE_FORMAT_PCM && mixFmt->wBitsPerSample == 16) {
            isPcm16 = true;
        } else if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
            const auto *ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(mixFmt);
            if (IsEqualGUID(ext->SubFormat, kSubtypeIeeeFloat) && mixFmt->wBitsPerSample == 32)
                isFloat = true;
            else if (IsEqualGUID(ext->SubFormat, kSubtypePcm) && mixFmt->wBitsPerSample == 16)
                isPcm16 = true;
        }
        const UINT32 channels = mixFmt->nChannels;
        const UINT32 sampleRate = mixFmt->nSamplesPerSec;
        if ((!isFloat && !isPcm16) || channels == 0 || sampleRate == 0) {
            queue->fail(QStringLiteral("系统声音格式不受支持"));
            return;
        }

        // 20 ms 缓冲区，共享回环模式（采集系统播放声音，不使用麦克风）
        constexpr REFERENCE_TIME kBufferDuration = 200000;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                      kBufferDuration, 0, mixFmt, nullptr))) {
            queue->fail(QStringLiteral("无法初始化系统声音回环采集"));
            return;
        }

        IAudioCaptureClient *capture = nullptr;
        if (FAILED(client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void **>(&capture)))
            || !capture) {
            queue->fail(QStringLiteral("无法创建系统音频采集客户端"));
            return;
        }
        ComPtrGuard capGuard{capture};

        if (FAILED(client->Start())) {
            queue->fail(QStringLiteral("无法启动系统声音采集"));
            return;
        }

        const double step = static_cast<double>(sampleRate) / 48000.0;
        double resamplePos = 0.0;
        float lastSample = 0.0f;
        bool hasLastSample = false;
        std::vector<float> monoBuf;
        std::vector<float> outBuf;

        while (!stopFlag.load()) {
            UINT32 packetFrames = 0;
            HRESULT hr = capture->GetNextPacketSize(&packetFrames);
            if (FAILED(hr)) {
                queue->fail(QStringLiteral("系统声音采集已中断"));
                break;
            }
            if (packetFrames == 0) {
                if (stopEvent)
                    WaitForSingleObject(stopEvent, 5);
                else
                    Sleep(5);
                continue;
            }

            while (packetFrames > 0 && !stopFlag.load()) {
                BYTE *data = nullptr;
                UINT32 numFrames = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
                if (FAILED(hr)) {
                    queue->fail(QStringLiteral("读取系统声音数据失败"));
                    break;
                }

                monoBuf.resize(numFrames);
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                    std::fill(monoBuf.begin(), monoBuf.end(), 0.0f);
                } else if (isFloat) {
                    const auto *src = reinterpret_cast<const float *>(data);
                    const float invCh = 1.0f / static_cast<float>(channels);
                    for (UINT32 i = 0; i < numFrames; ++i) {
                        float sum = 0.0f;
                        for (UINT32 c = 0; c < channels; ++c)
                            sum += src[i * channels + c];
                        monoBuf[i] = sum * invCh;
                    }
                } else {
                    const auto *src = reinterpret_cast<const qint16 *>(data);
                    const float invScale = 1.0f / (32768.0f * static_cast<float>(channels));
                    for (UINT32 i = 0; i < numFrames; ++i) {
                        float sum = 0.0f;
                        for (UINT32 c = 0; c < channels; ++c)
                            sum += static_cast<float>(src[i * channels + c]);
                        monoBuf[i] = sum * invScale;
                    }
                }
                capture->ReleaseBuffer(numFrames);

                // 重采样至 48 kHz 单声道 float32
                outBuf.clear();
                if (sampleRate == 48000) {
                    outBuf = monoBuf;
                } else if (!monoBuf.empty()) {
                    const auto n = static_cast<double>(monoBuf.size());
                    while (resamplePos < n) {
                        float s0 = 0.0f;
                        float s1 = 0.0f;
                        double frac = 0.0;
                        if (resamplePos < 0.0) {
                            s0 = hasLastSample ? lastSample : monoBuf[0];
                            s1 = monoBuf[0];
                            frac = resamplePos + 1.0;
                        } else {
                            const auto idx = static_cast<size_t>(resamplePos);
                            frac = resamplePos - static_cast<double>(idx);
                            s0 = monoBuf[idx];
                            s1 = (idx + 1 < monoBuf.size()) ? monoBuf[idx + 1] : monoBuf.back();
                        }
                        outBuf.push_back(static_cast<float>(s0 + (s1 - s0) * frac));
                        resamplePos += step;
                    }
                    resamplePos -= n;
                    lastSample = monoBuf.back();
                    hasLastSample = true;
                }

                if (!outBuf.empty()) {
                    const int byteCount = static_cast<int>(outBuf.size() * sizeof(float));
                    std::lock_guard guard(queue->lock);
                    if (queue->closed)
                        break;
                    if (queue->floats.size() + byteCount > 48000) {
                        queue->error = QStringLiteral("采集积压，已停止");
                        break;
                    }
                    queue->floats.append(reinterpret_cast<const char *>(outBuf.data()), byteCount);
                }

                hr = capture->GetNextPacketSize(&packetFrames);
                if (FAILED(hr)) {
                    queue->fail(QStringLiteral("系统声音采集已中断"));
                    break;
                }
            }
        }

        client->Stop();
    }
};

bool saveWave(const QString &path, QByteArray bytes, int rate)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    for (char &c : bytes)
        c = char(quint8(c) ^ 128); // WAV 8-bit PCM 使用无符号字节
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + bytes.size() + (bytes.size() % 2));
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate)
        << quint16(1) << quint16(8);
    out.writeRawData("data", 4);
    out << quint32(bytes.size());
    if (bytes.size() % 2)
        bytes.append('\0');
    return out.status() == QDataStream::Ok && file.write(bytes) == bytes.size() && file.commit();
}

void audioDialog(QWidget *parent, DataSource *source)
{
    QDialog dlg(parent);
    dlg.setWindowTitle(QStringLiteral("音频处理"));
    dlg.setMinimumWidth(430);
    QFormLayout form(&dlg);

    QComboBox input, output, rate;
    input.addItems({QStringLiteral("Windows 系统声音"),
                    QStringLiteral("测试音 · 440 Hz"),
                    QStringLiteral("本地音频文件")});
    output.addItems({QStringLiteral("仅预览电平"),
                     QStringLiteral("保存 WAV 文件"),
                     QStringLiteral("串口 · Velix 电机 PCM（实验）")});
    rate.addItems({QStringLiteral("8 kHz"), QStringLiteral("16 kHz"), QStringLiteral("48 kHz")});

    QSpinBox gain;
    gain.setRange(0, 100);
    gain.setSuffix(QStringLiteral(" %"));
    gain.setValue(30);

    QCheckBox hp(QStringLiteral("滤除直流和低频"));
    hp.setChecked(true);

    QProgressBar level;
    QLabel note, status(QStringLiteral("未开始 · 单声道 8 位"));
    note.setWordWrap(true);
    status.setWordWrap(true);
    QPushButton toggle(QStringLiteral("开始"));

    form.addRow(QStringLiteral("输入"), &input);
    QPushButton choose(QStringLiteral("选择音频文件…"));
    QSpinBox offset;
    offset.setRange(0, 86400);
    offset.setSuffix(QStringLiteral(" 秒"));
    form.addRow(QStringLiteral("文件"), &choose);
    form.addRow(QStringLiteral("起始位置"), &offset);

    QString filename;
    QByteArray decoded;
    QObject::connect(&choose, &QPushButton::clicked, &dlg, [&] {
        auto f = QFileDialog::getOpenFileName(
            &dlg, QStringLiteral("选择音频"), {},
            QStringLiteral("音频 (*.wav *.mp3 *.m4a *.aac *.flac *.wma);;全部文件 (*)"));
        if (!f.isEmpty()) {
            filename = f;
            choose.setText(QFileInfo(f).fileName().left(36));
            choose.setToolTip(f);
        }
    });
    auto fileMode = [&] {
        form.setRowVisible(&choose, input.currentIndex() == 2);
        form.setRowVisible(&offset, input.currentIndex() == 2);
    };
    QObject::connect(&input, &QComboBox::currentIndexChanged, &dlg, fileMode);
    fileMode();

    form.addRow(QStringLiteral("输出"), &output);
    form.addRow(QStringLiteral("采样率"), &rate);
    form.addRow(QStringLiteral("增益"), &gain);
    form.addRow(&hp);
    form.addRow(&note);
    form.addRow(QStringLiteral("电平"), &level);
    form.addRow(&status);
    form.addRow(&toggle);

    QPointer<SerialSource> port = qobject_cast<SerialSource *>(source);
    note.setTextFormat(Qt::PlainText);
    status.setTextFormat(Qt::PlainText);
    auto serial = [&] { return output.currentIndex() == 2; };
    auto info = [&] {
        if (serial())
            rate.setCurrentIndex(0);
        rate.setEnabled(!serial());
        note.setText(serial()
                         ? QStringLiteral("当前设备 %1\n仅停机试播，最长 10 秒。换设备请退出后重新连接。")
                               .arg(port ? port->description() : QStringLiteral("未连接串口"))
                         : QStringLiteral("最长 60 秒。仅采集系统播放音频，不使用麦克风，不发送设备指令。"));
    };
    QObject::connect(&output, &QComboBox::currentIndexChanged, &dlg, info);
    info();

    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QElapsedTimer clock;
    AudioPipeline::Converter convert;
    QueuePtr q;
    std::unique_ptr<WasapiCapture> cap;
    QByteArray pending, wav, rx;
    QString path;
    int hz = 8000;
    quint8 seq = 0;
    bool received = false;
    qint64 origin = 0;
    qint64 sentAt = -1, ackAt = -1, next = 0, generated = 0;

    auto finish = [&](QString msg) {
        if (!tick.isActive())
            return;
        tick.stop();
        if (q) {
            std::lock_guard guard(q->lock);
            q->closed = true;
        }
        cap.reset();
        if (serial() && port && port->isOpen() && sentAt >= 0)
            port->write("PCM END\r\n");
        if (output.currentIndex() == 1 && !wav.isEmpty())
            msg += saveWave(path, wav, hz) ? QStringLiteral(" · WAV 已保存") : QStringLiteral(" · 保存失败");
        input.setEnabled(true);
        output.setEnabled(true);
        rate.setEnabled(!serial());
        toggle.setText(QStringLiteral("开始"));
        level.setValue(0);
        status.setText(msg);
        wav.clear();
        pending.clear();
        decoded.clear();
        choose.setEnabled(true);
        offset.setEnabled(true);
    };

    if (port) {
        QObject::connect(port, &DataSource::closed, &dlg, [&] {
            if (serial())
                finish(QStringLiteral("串口已断开"));
        });
        QObject::connect(port, &DataSource::bytesReceived, &dlg, [&](const QByteArray &data) {
            if (!tick.isActive() || !serial() || sentAt < 0)
                return;
            rx += data;
            if (rx.contains("#VAL PCM=0\r\n")) {
                finish(QStringLiteral("设备拒绝播放，请检查停机状态和冷却时间"));
                return;
            }
            if (rx.contains("#VAL PCM=1\r\n")) {
                if (ackAt < 0) {
                    pending.clear();
                    next = clock.elapsed();
                    origin = next;
                    generated = 0;
                    convert.phase = 0;
                }
                ackAt = clock.elapsed();
                rx.clear();
            } else {
                rx = rx.right(11);
            }
        });
    }

    QObject::connect(&toggle, &QPushButton::clicked, &dlg, [&] {
        if (tick.isActive()) {
            finish(QStringLiteral("已停止"));
            return;
        }
        if (serial()) {
            if (!port || !port->isOpen()) {
                status.setText(QStringLiteral("请先连接目标串口"));
                return;
            }
            if (QMessageBox::warning(
                    &dlg, QStringLiteral("电机试播"),
                    QStringLiteral("将向当前串口发送音频，电机可能振动。确认设备支持 PCM、已停机并固定，人员远离转动部件？"),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                != QMessageBox::Yes) {
                return;
            }
            if (!port || !port->isOpen())
                return;
        }
        if (output.currentIndex() == 1) {
            path = QFileDialog::getSaveFileName(&dlg, QStringLiteral("保存音频"),
                                                QStringLiteral("audio.wav"), QStringLiteral("WAV (*.wav)"));
            if (path.isEmpty())
                return;
        }
        if (input.currentIndex() == 2) {
            if (filename.isEmpty()) {
                status.setText(QStringLiteral("请先选择音频文件"));
                return;
            }
            if (output.currentIndex() == 1 && QFileInfo(filename) == QFileInfo(path)) {
                status.setText(QStringLiteral("请另选输出文件，避免覆盖源文件"));
                return;
            }
            decoded = decodeAudioFile(filename, serial() ? 10 : 60, offset.value());
            if (decoded.isEmpty()) {
                status.setText(QStringLiteral("无法读取单声道或立体声音频，请检查格式和起始位置"));
                return;
            }
        }
        choose.setEnabled(false);
        offset.setEnabled(false);
        input.setEnabled(false);
        output.setEnabled(false);
        rate.setEnabled(false);
        toggle.setText(QStringLiteral("停止"));
        status.setText(QStringLiteral("等待音频输入…"));
        convert = {};
        convert.divisor = rate.currentIndex() == 0 ? 6 : rate.currentIndex() == 1 ? 3 : 1;
        hz = 48000 / convert.divisor;
        q = std::make_shared<AudioQueue>();
        origin = 0;
        received = false;
        rx.clear();
        sentAt = ackAt = -1;
        seq = 0;
        generated = 0;
        clock.restart();
        tick.start(5);
        if (input.currentIndex() == 0)
            cap = std::make_unique<WasapiCapture>(q);
    });

    QObject::connect(&tick, &QTimer::timeout, &dlg, [&] {
        const qint64 ms = clock.elapsed();
        if (ms >= 60000 || (serial() && sentAt >= 0 && ms - sentAt >= 9800)) {
            finish(QStringLiteral("本次处理结束"));
            return;
        }
        QByteArray raw;
        QString err;
        {
            std::lock_guard guard(q->lock);
            raw.swap(q->floats);
            err = q->error;
        }
        if (!err.isEmpty()) {
            finish(err);
            return;
        }
        if (input.currentIndex() == 2) {
            if (serial() && ackAt < 0 && sentAt >= 0) {
                if (ms - sentAt > 600)
                    finish(QStringLiteral("设备未确认，请检查固件和连接"));
                return;
            }
            const auto due = (ms - origin) * 48;
            if (due - generated > 12000) {
                finish(QStringLiteral("调度延迟过大"));
                return;
            }
            const auto frames = qMin<qint64>(due - generated, decoded.size() / 4 - generated);
            if (frames > 0) {
                raw = decoded.mid(static_cast<int>(generated * 4), static_cast<int>(frames * 4));
                generated += frames;
            } else if (generated * 4 == decoded.size()) {
                if (!serial() || due - generated >= 4800) {
                    finish(QStringLiteral("音频处理完成"));
                    return;
                }
                raw = QByteArray(static_cast<int>((due - generated) * 4), 0).left(960);
            }
        } else if (input.currentIndex() == 1) {
            if (ms * 48 - generated > 12000) {
                finish(QStringLiteral("调度延迟过大"));
                return;
            }
            while (generated < ms * 48) {
                const float v = std::sin(6.283185307f * 440.0f * static_cast<float>(generated++ % 48000) / 48000.0f);
                raw.append(reinterpret_cast<const char *>(&v), sizeof(v));
            }
        }
        convert.highPass = hp.isChecked();
        auto block = convert.convert(reinterpret_cast<const float *>(raw.constData()),
                                     raw.size() / 4, gain.value() / 100.0f);
        if (input.currentIndex() == 2 && serial() && sentAt < 0 && !block.isEmpty())
            convert = {};
        if (!received && block.isEmpty() && ms > 15000) {
            finish(QStringLiteral("没有收到系统音频，请检查系统播放设备和音频输出"));
            return;
        }
        if (!block.isEmpty()) {
            received = true;
            int peak = 0;
            for (char c : block)
                peak = std::max(peak, std::abs(int(qint8(c))));
            level.setValue(peak * 100 / 127);
            if (output.currentIndex() == 1)
                wav += block;
            if (!serial())
                status.setText(QStringLiteral("正在处理 · %1 秒").arg(ms / 1000));
        }
        if (!serial())
            return;
        if (!port || !port->isOpen()) {
            finish(QStringLiteral("串口已断开"));
            return;
        }
        if (sentAt < 0) {
            if (block.isEmpty())
                return;
            sentAt = ms;
            status.setText(QStringLiteral("等待设备确认…"));
            if (port->write("PCM BEGIN\r\n") != 11)
                finish(QStringLiteral("握手发送失败"));
            return;
        }
        if (ackAt < 0) {
            if (ms - sentAt > 600)
                finish(QStringLiteral("设备未确认，请检查固件和连接"));
            return;
        }
        if (ms - ackAt > 350) {
            finish(QStringLiteral("设备应答超时"));
            return;
        }
        pending += block;
        if (pending.size() > 800 || ms - next > 80) {
            finish(QStringLiteral("音频积压，已停止"));
            return;
        }
        for (int i = 0; i < 3 && pending.size() >= 40 && next <= ms; ++i) {
            auto packet = AudioPipeline::motorFrame(seq++, pending.left(40));
            pending.remove(0, 40);
            if (port->write(packet) != packet.size()) {
                finish(QStringLiteral("串口发送失败"));
                return;
            }
            next += 5;
        }
        status.setText(QStringLiteral("正在发送 · %1 秒").arg((ms - sentAt) / 1000));
    });

    dlg.exec();
    finish(QStringLiteral("已关闭"));
    if (port)
        QObject::disconnect(port, nullptr, &dlg, nullptr);
}

} // namespace

void showAudioProcessing(QWidget *parent, DataSource *source)
{
    audioDialog(parent, source);
}

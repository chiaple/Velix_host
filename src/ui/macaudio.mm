#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <CoreMedia/CoreMedia.h>
#include "macaudio.h"
#include "macaudiofile.h"
#include "audiopipeline.h"
#include "comm/serialsource.h"
#include "ui/audiorouting.h"
#include <QDialog>
#include <QFormLayout>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QProgressBar>
#include <QMessageBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QSaveFile>
#include <QDataStream>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
#include <mutex>
#include <memory>

// Capture callbacks never access Qt widgets. Keep the queue bounded even if the GUI stalls.
struct AudioQueue {
    int channels=1;
    std::mutex lock;
    QByteArray floats;
    QString error;
    bool closed=false;
    void fail(QString msg) { std::lock_guard guard(lock); error=msg; }
};
using QueuePtr=std::shared_ptr<AudioQueue>;

API_AVAILABLE(macos(13.0))
@interface VXAudio : NSObject<SCStreamOutput,SCStreamDelegate> {
@public
    QueuePtr queue;
    SCStream *stream;
}
@end
@implementation VXAudio
- (void)stream:(SCStream *)sender didStopWithError:(NSError *)error {
    queue->fail(QString::fromNSString(error.localizedDescription));
}
- (void)stream:(SCStream *)sender didOutputSampleBuffer:(CMSampleBufferRef)b ofType:(SCStreamOutputType)type {
    if (type!=SCStreamOutputTypeAudio || !CMSampleBufferDataIsReady(b)) return;
    auto fmt=CMSampleBufferGetFormatDescription(b);
    auto asbd=fmt ? CMAudioFormatDescriptionGetStreamBasicDescription(fmt) : nullptr;
    auto data=CMSampleBufferGetDataBuffer(b);
    if (!data || !asbd || asbd->mSampleRate!=48000 || asbd->mChannelsPerFrame!=UInt32(queue->channels) ||
        asbd->mBitsPerChannel!=32 || !(asbd->mFormatFlags & kAudioFormatFlagIsFloat)) {
        queue->fail(QStringLiteral("系统声音格式不受支持"));
        return;
    }
    auto frames=CMSampleBufferGetNumSamples(b);
    if (frames<=0 || frames>12000) return;
    QByteArray raw(frames*4*queue->channels,Qt::Uninitialized);
    if (queue->channels==2 && (asbd->mFormatFlags & kAudioFormatFlagIsNonInterleaved)) {
        alignas(AudioBufferList) char memory[sizeof(AudioBufferList)+sizeof(AudioBuffer)]={};
        auto *list=reinterpret_cast<AudioBufferList*>(memory);
        CMBlockBufferRef retained=nullptr;
        auto code=CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(b,nullptr,list,sizeof(memory),
            nullptr,nullptr,0,&retained);
        bool valid=!code && list->mNumberBuffers==2;
        for (int c=0;c<2 && valid;++c) {
            const auto &buf=list->mBuffers[c];
            valid=buf.mData && buf.mDataByteSize>=frames*4;
            if (valid) for (int i=0;i<frames;++i)
                reinterpret_cast<float*>(raw.data())[2*i+c]=static_cast<float*>(buf.mData)[i];
        }
        if (retained) CFRelease(retained);
        if (!valid) {queue->fail(QStringLiteral("无法读取立体声数据"));return;}
    } else if (CMBlockBufferCopyDataBytes(data,0,raw.size(),raw.data())!=0) return;
    std::lock_guard guard(queue->lock);
    if (queue->closed) return;
    if (queue->floats.size()+raw.size()>48000*queue->channels) queue->error=QStringLiteral("采集积压，已停止");
    else queue->floats+=raw;
}
@end

API_AVAILABLE(macos(13.0))
static void capture(VXAudio *sink)
{
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:YES
        completionHandler:^(SCShareableContent *content, NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (sink->queue->closed) return;
            if (error || !content.displays.count) {
                sink->queue->fail(QStringLiteral("请检查系统设置中的屏幕与系统音频录制权限"));
                return;
            }
            auto filter=[[SCContentFilter alloc] initWithDisplay:content.displays.firstObject excludingWindows:@[]];
            auto cfg=[SCStreamConfiguration new];
            cfg.capturesAudio=YES;
            cfg.excludesCurrentProcessAudio=YES;
            cfg.channelCount=sink->queue->channels;
            cfg.sampleRate=48000;
            cfg.width=cfg.height=16;
            sink->stream=[[SCStream alloc] initWithFilter:filter configuration:cfg delegate:sink];
            NSError *err=nil;
            if (![sink->stream addStreamOutput:sink type:SCStreamOutputTypeAudio
                    sampleHandlerQueue:dispatch_queue_create("velix.audio",DISPATCH_QUEUE_SERIAL) error:&err]) {
                sink->queue->fail(QStringLiteral("无法创建系统音频流"));
                return;
            }
            [sink->stream startCaptureWithCompletionHandler:^(NSError *e) {
                if (e) sink->queue->fail(QString::fromNSString(e.localizedDescription));
            }];
        });
    }];
}

static bool saveWave(QString path, QByteArray bytes, int rate)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    for (char &c:bytes) c=char(quint8(c)^128); // WAV stores 8-bit samples unsigned
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);
    out << quint32(36+bytes.size()+(bytes.size()%2));
    out.writeRawData("WAVEfmt ",8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate)
        << quint16(1) << quint16(8);
    out.writeRawData("data",4);
    out << quint32(bytes.size());
    if (bytes.size()%2) bytes.append('\0');
    return out.status()==QDataStream::Ok && file.write(bytes)==bytes.size() && file.commit();
}

API_AVAILABLE(macos(13.0))
static void audioDialog(QWidget *parent,DataSource *source)
{
    QDialog dlg(parent);
    dlg.setWindowTitle("音频处理");
    dlg.setMinimumWidth(430);
    QFormLayout form(&dlg);
    AudioRouting routing(source ? source->description() : QString());
    QComboBox input,output,rate;
    input.addItems({"Mac 系统声音（不含本应用）","测试音 · 440 Hz","本地音频文件"});
    output.addItems({"仅预览电平","保存 WAV 文件","串口 · Velix 电机 PCM（实验）"});
    rate.addItems({"8 kHz","16 kHz","48 kHz"});
    QSpinBox gain;
    gain.setRange(0,100); gain.setSuffix(" %"); gain.setValue(30);
    QCheckBox hp("滤除直流和低频"); hp.setChecked(true);
    QProgressBar level;
    QLabel note, status("未开始 · 单声道 8 位");
    note.setWordWrap(true); status.setWordWrap(true);
    QPushButton toggle("开始");
    form.addRow("输入",&input);
    QPushButton choose("选择音频文件…");
    QSpinBox offset;
    offset.setRange(0,86400); offset.setSuffix(" 秒");
    form.addRow("文件",&choose); form.addRow("起始位置",&offset);
    QString filename;
    QByteArray decoded;
    QObject::connect(&choose,&QPushButton::clicked,&dlg,[&]{
        auto f=QFileDialog::getOpenFileName(&dlg,"选择音频",{},"音频 (*.wav *.mp3 *.m4a *.aac *.aiff *.flac);;全部文件 (*)");
        if (!f.isEmpty()) {filename=f; choose.setText(QFileInfo(f).fileName().left(36)); choose.setToolTip(f);}
    });
    auto fileMode=[&]{
        form.setRowVisible(&choose,input.currentIndex()==2);
        form.setRowVisible(&offset,input.currentIndex()==2);
    };
    QObject::connect(&input,&QComboBox::currentIndexChanged,&dlg,fileMode);
    fileMode();
    form.addRow("输出",&output);
    form.addRow(QStringLiteral("声道映射"),&routing);
    form.addRow("采样率",&rate); form.addRow("增益",&gain); form.addRow(&hp);
    form.addRow(&note); form.addRow("电平",&level); form.addRow(&status); form.addRow(&toggle);
    QPointer<SerialSource> port=qobject_cast<SerialSource *>(source);
    note.setTextFormat(Qt::PlainText); status.setTextFormat(Qt::PlainText);
    auto serial=[&]{return output.currentIndex()==2;};
    auto info = [&]{
        form.setRowVisible(&routing,serial());
        if (serial()) rate.setCurrentIndex(0);
        rate.setEnabled(!serial());
        note.setText(serial() ? QString("当前设备 %1\n仅停机试播，最长 10 秒。换设备请退出后重新连接。")
                         .arg(port ? port->description() : QStringLiteral("未连接串口")) :
                         QStringLiteral("最长 60 秒。仅采集音频，不使用麦克风，不发送设备指令。"));
    };
    QObject::connect(&output,&QComboBox::currentIndexChanged,&dlg,info);
    info();
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QElapsedTimer clock;
    AudioPipeline::Bank bank;
    int lanes=1;
    QByteArray map,hello;
    auto ackKey=[&]{return lanes==1 ? QByteArray("#VAL PCM=") : QByteArray("#VAL PCMX=");};
    QueuePtr q;
    VXAudio *sink=nil;
    QByteArray pending,wav,rx;
    QString path;
    int hz=8000;
    quint8 seq=0;
    bool received=false;
    qint64 origin=0;
    qint64 sentAt=-1,ackAt=-1,next=0,generated=0;
    auto finish=[&](QString msg){
        if (!tick.isActive()) return;
        tick.stop();
        { std::lock_guard guard(q->lock); q->closed=true; }
        if (sink) {
            [sink->stream stopCaptureWithCompletionHandler:nil];
            sink->stream=nil;
            sink=nil;
        }
        if (serial() && port && port->isOpen() && sentAt>=0) port->write("PCM END\r\n");
        if (output.currentIndex()==1 && !wav.isEmpty())
            msg+=saveWave(path,wav,hz) ? " · WAV 已保存" : " · 保存失败";
        routing.setEnabled(true); input.setEnabled(true); output.setEnabled(true); rate.setEnabled(!serial());
        toggle.setText("开始"); level.setValue(0); status.setText(msg);
        wav.clear(); pending.clear(); decoded.clear();
        choose.setEnabled(true); offset.setEnabled(true);
    };
    if (port) {
        QObject::connect(port,&DataSource::closed,&dlg,[&]{if(serial()) finish("串口已断开");});
        QObject::connect(port,&DataSource::bytesReceived,&dlg,[&](const QByteArray &data){
            if (!tick.isActive() || !serial() || sentAt<0) return;
            rx+=data;
            if (rx.contains(ackKey()+"0\r\n")) { finish("设备拒绝播放，请检查停机状态和冷却时间"); return; }
            if (rx.contains(ackKey()+"1\r\n")) {
                if (ackAt<0) { pending.clear(); next=clock.elapsed(); origin=next; generated=0; bank={}; routing.save(); }
                ackAt=clock.elapsed();
                rx.clear();
            } else rx=rx.right(12);
        });
    }
    QObject::connect(&toggle,&QPushButton::clicked,&dlg,[&]{
        if (tick.isActive()) { finish("已停止"); return; }
        lanes=serial() ? routing.channels() : 1;
        map=serial() ? routing.mapping() : QByteArray();
        hello=AudioPipeline::begin(map);
        if (hello.isEmpty()) {status.setText(QStringLiteral("每个声道须选择不同的电机"));return;}
        if (!input.currentIndex() && lanes>2) {
            status.setText(QStringLiteral("Mac 系统声音最多两路，请使用多声道文件或测试音"));return;
        }
        if (serial()) {
            if (!port || !port->isOpen()) {status.setText("请先连接目标串口");return;}
            if (QMessageBox::warning(&dlg,"电机试播",routing.summary()+QStringLiteral("将向当前串口发送音频，电机可能振动。确认设备支持 PCM、已停机并固定，人员远离转动部件？"),
                                     QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
            if (!port || !port->isOpen()) return;
        }
        if (output.currentIndex()==1) {
            path=QFileDialog::getSaveFileName(&dlg,"保存音频","audio.wav","WAV (*.wav)");
            if (path.isEmpty()) return;
        }
        if (input.currentIndex()==2) {
            if (filename.isEmpty()) {status.setText("请先选择音频文件");return;}
            if (output.currentIndex()==1 && QFileInfo(filename)==QFileInfo(path)) {
                status.setText("请另选输出文件，避免覆盖源文件");return;
            }
            decoded=decodeAudioFile(filename,serial()?10:60,offset.value(),lanes);
            if (decoded.isEmpty()) {status.setText("无法读取音频或声道数不匹配，请检查格式和起始位置");return;}
        }
        choose.setEnabled(false); offset.setEnabled(false);
        routing.setEnabled(false); input.setEnabled(false); output.setEnabled(false); rate.setEnabled(false);
        toggle.setText("停止"); status.setText("等待音频输入…");
        bank={};
        hz=rate.currentIndex()==0 ? 8000 : rate.currentIndex()==1 ? 16000 : 48000;
        q=std::make_shared<AudioQueue>();
        q->channels=lanes;
        origin=0; received=false; rx.clear(); sentAt=ackAt=-1; seq=0; generated=0;
        clock.restart(); tick.start(5);
        if (!input.currentIndex()) { sink=[VXAudio new]; sink->queue=q; capture(sink); }
    });
    QObject::connect(&tick,&QTimer::timeout,&dlg,[&]{
        qint64 ms=clock.elapsed();
        if (ms>=60000 || (serial() && sentAt>=0 && ms-sentAt>=9800)) {finish("本次处理结束");return;}
        QByteArray raw;
        QString err;
        { std::lock_guard guard(q->lock); raw.swap(q->floats); err=q->error; }
        if (!err.isEmpty()) { finish(err); return; }
        if (input.currentIndex()==2) {
            if (serial() && ackAt<0 && sentAt>=0) {
                if (ms-sentAt>600) finish("设备未确认，请检查固件和连接");
                return;
            }
            auto due=(ms-origin)*48;
            if (due-generated>12000) {finish("调度延迟过大");return;}
            auto frames=qMin<qint64>(due-generated,decoded.size()/(4*lanes)-generated);
            if (frames>0) {
                raw=decoded.mid(generated*4*lanes,frames*4*lanes);
                generated+=frames;
            } else if (generated*4*lanes==decoded.size()) {
                if (!serial() || due-generated>=4800) { finish("音频处理完成"); return; }
                raw=QByteArray(960*lanes,0);
            }
        } else if (input.currentIndex()==1) {
            if ((ms-origin)*48-generated>12000) {finish("调度延迟过大");return;}
            while (generated<(ms-origin)*48) {
                for (int c=0;c<lanes;++c) {
                    float v=std::sin(6.283185307*(440+110*c)*(generated%48000)/48000.);
                    raw.append(reinterpret_cast<const char*>(&v),sizeof(v));
                }
                ++generated;
            }
        }
        auto block=bank.run(raw,lanes,gain.value()/100.f,hp.isChecked(),48000/hz);
        if (!received && block.isEmpty() && ms>15000) {
            finish("没有收到系统音频，请检查权限和音频输入"); return;
        }
        if (!block.isEmpty()) {
            received=true;
            int peak=0;
            for (char c:block) peak=std::max(peak,std::abs(int(qint8(c))));
            level.setValue(peak*100/127);
            if (output.currentIndex()==1) wav+=block;
            if (!serial()) status.setText(QString("正在处理 · %1 秒").arg(ms/1000));
        }
        if (!serial()) return;
        if (!port || !port->isOpen()) {finish("串口已断开");return;}
        if (sentAt<0) {
            if (block.isEmpty()) return;
            sentAt=ms;
            status.setText("等待设备确认…");
            if (port->write(hello)!=hello.size()) finish("握手发送失败");
            return;
        }
        if (ackAt<0) { if (ms-sentAt>600) finish("设备未确认，请检查固件和连接"); return; }
        if (ms-ackAt>350) {finish("设备应答超时");return;}
        pending+=block;
        if (pending.size()>800*lanes || ms-next>80) {finish("音频积压，已停止");return;}
        for (int i=0;i<(lanes>6 ? 2 : 3) && pending.size()>=40*lanes && next<=ms;++i) {
            auto packet=AudioPipeline::group(seq++,map,pending.left(40*lanes));
            pending.remove(0,40*lanes);
            if (port->write(packet)!=packet.size()) {finish("串口发送失败");return;}
            next+=5;
        }
        status.setText(QString("正在发送 · %1 秒").arg((ms-sentAt)/1000));
    });
    dlg.exec();
    finish("已关闭");
    if (port) QObject::disconnect(port,nullptr,&dlg,nullptr);
}

void showAudioProcessing(QWidget *parent,DataSource *source)
{
    if (@available(macOS 13.0,*)) audioDialog(parent,source);
    else QMessageBox::information(parent,"音频处理","需 macOS 13 或更新系统");
}

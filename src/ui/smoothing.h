#pragma once

#include <QObject>

// 平滑的两个总开关，在「设置」→「常规」里，整个程序一份(存在设置里)：
//   - 时间轴平滑：拖时间轴滑块、点滑轨、在滑条上滚滚轮时，画面平滑地跟过去；关了就直接到位
//   - 纵轴平滑：自动纵轴的范围变了时滑过去(波形图、频谱图)；关了就一下跳过去
// 默认都开。原来纵轴平滑在每个波形控件的右键菜单里，2026-11 收到设置里统一管
namespace Smoothing {

bool timeline();
void setTimeline(bool on);
bool axis();
void setAxis(bool on);

// 波形图最高刷新率(Hz)：0 = 跟屏幕一样。屏幕 144 Hz、开着几个大波形图时，每秒画 144 次很占主线程，
// 设成 60 能省一大半。按屏幕刷新的整数分之一画(144 Hz 设 60 实际是隔两次画一次，48 Hz)，节奏均匀不抖
int waveformMaxFps();
void setWaveformMaxFps(int fps);
// 按屏幕刷新率和上限算：每几次屏幕刷新画一次(至少 1)
int frameDivisor(double screenRate, int maxFps);

// 示波器用显卡绘制(见 WaveformGpuLayer)。默认只在 macOS 上开；改了重启程序后生效
// (要在主窗口建好之前决定窗口用不用显卡合成，见 main.cpp)
bool waveformGpu();
void setWaveformGpu(bool on);

// 开关改了发 changed：已经建好的波形图、频谱图接上它跟着改
class Notifier : public QObject
{
    Q_OBJECT
signals:
    void changed();
};
Notifier *notifier();

}  // namespace Smoothing

"""生成内置提示音(done / error / notice / alarm / chime 五个 .wav)。

只用 Python 标准库：每个音是正弦波(加一点泛音让声音圆润)乘一个包络(开头快速升起、后面慢慢衰减，
避免咔哒声)。改了这里的参数，运行一次 `python3 gen_sounds.py` 重新生成，再重新编译程序。
"""
import math
import struct
import wave
from pathlib import Path

RATE = 22050  # 采样率：提示音用不着 44.1k，文件小一半


def tone(freq, length, decay=6.0, volume=0.5, harmonics=((2, 0.25), (3, 0.08))):
    """一个音：freq 赫兹、length 秒，指数衰减；harmonics 是 (倍频, 音量) 的泛音。"""
    samples = []
    count = int(RATE * length)
    attack = int(RATE * 0.005)  # 5 ms 升起来，不然开头"啪"一声
    for i in range(count):
        t = i / RATE
        env = math.exp(-decay * t) * min(1.0, i / max(1, attack))
        env *= min(1.0, (count - i) / (RATE * 0.01))  # 最后 10 ms 收掉
        value = math.sin(2 * math.pi * freq * t)
        for mult, amp in harmonics:
            value += amp * math.sin(2 * math.pi * freq * mult * t)
        samples.append(volume * env * value / (1 + sum(a for _, a in harmonics)))
    return samples


def silence(length):
    return [0.0] * int(RATE * length)


def mix(*tracks):
    """几条音轨叠在一起(按最长的那条)，用来做和弦"""
    length = max(len(t) for t in tracks)
    return [sum(t[i] for t in tracks if i < len(t)) for i in range(length)]


def delayed(samples, seconds):
    return silence(seconds) + samples


def save(name, samples):
    path = Path(__file__).with_name(name + '.wav')
    peak = max(1e-9, max(abs(s) for s in samples))
    scale = min(1.0, 0.9 / peak)  # 不削波
    with wave.open(str(path), 'wb') as f:
        f.setnchannels(1)
        f.setsampwidth(2)
        f.setframerate(RATE)
        f.writeframes(b''.join(struct.pack('<h', int(s * scale * 32767)) for s in samples))
    print(f'{path.name}: {len(samples) / RATE:.2f} 秒')


# 完成：叮咚，往上走的两个音(C6 → G6)
save('done', tone(1047, 0.18, decay=8) + tone(1568, 0.45, decay=6))
# 出错：两声低沉的，往下走(E4 → A3)，泛音多一点听着更"闷"
save('error', tone(330, 0.22, decay=5, harmonics=((2, 0.5), (3, 0.3))) + silence(0.05)
     + tone(220, 0.35, decay=5, harmonics=((2, 0.5), (3, 0.3))))
# 提醒：叮一声(A5)，尾音长
save('notice', tone(880, 0.6, decay=5))
# 警报：急促的四下滴滴
save('alarm', sum(([*tone(1200, 0.08, decay=2, volume=0.6), *silence(0.06)] for _ in range(4)), []))
# 铃声：E6、G6、C7 依次响起，叠在一起
save('chime', mix(tone(1319, 1.0, decay=4), delayed(tone(1568, 0.9, decay=4), 0.12),
                  delayed(tone(2093, 0.8, decay=4), 0.24)))

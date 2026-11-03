#!/usr/bin/env python3
"""模拟一个设备，往(虚拟)串口里发数据，用来在没有板子时测上位机。

开头发 #CH(通道名称和单位)和 #DT(每帧间隔)，然后按 RATE 帧/秒发两路 JustFloat 波形
(50 Hz 正弦 + 120 Hz 余弦)；上位机发来命令就回一行 "OK: 命令"。

用法(先用 socat / com0com 建好一对虚拟串口，上位机连一头，这个脚本连另一头)：
    python3 tools/fake_device.py                       Mac / Linux：默认 /tmp/velix-dev，1000 帧/秒
    python3 tools/fake_device.py /tmp/velix-dev 1500   改成 1500 帧/秒
    python tools/fake_device.py COM11                  Windows
需要 pyserial：pip install pyserial
"""
import math
import struct
import sys
import time

import serial  # pyserial

PORT = sys.argv[1] if len(sys.argv) > 1 else "/tmp/velix-dev"
RATE = int(sys.argv[2]) if len(sys.argv) > 2 else 1000  # 每秒多少帧
TAIL = b"\x00\x00\x80\x7f"                               # JustFloat 帧尾

ser = serial.Serial(PORT, 115200, timeout=0)
ser.write(b"#CH Ia[A],Ib[A]\r\n")
ser.write(f"#DT {1e6 / RATE:g}us\r\n".encode())
print(f"正在往 {PORT} 发数据：{RATE} 帧/秒，Ctrl+C 停止")

sent = 0
start = time.time()
try:
    while True:
        due = int((time.time() - start) * RATE)  # 按实际过去的时间算该发到第几帧，不会越发越慢
        chunk = bytearray()
        while sent < due:
            t = sent / RATE
            chunk += struct.pack("<2f", math.sin(2 * math.pi * 50 * t), 0.5 * math.cos(2 * math.pi * 120 * t))
            chunk += TAIL
            sent += 1
        if chunk:
            ser.write(chunk)
        command = ser.read(256)  # 上位机发来的命令
        if command:
            ser.write(b"OK: " + command.strip() + b"\r\n")
        time.sleep(0.005)
except KeyboardInterrupt:
    print(f"\n停止，一共发了 {sent} 帧")

#!/usr/bin/env bash
# 重新编译 assets/shaders 里的着色器(改了 .vert / .frag 之后跑)。
# 生成的 .qsb 一起提交：用户电脑上的 Qt 不一定装了 Shader Tools，编译时不现场生成。
# qsb 是 Qt Shader Tools 里的工具，云端容器的 /opt/velix-qt 里有
set -euo pipefail
cd "$(dirname "$0")/../assets/shaders"
QSB="${QSB:-/opt/velix-qt/lib/qt6/bin/qsb}"
for source in *.vert *.frag; do
    LC_ALL=C.UTF-8 "$QSB" --glsl "100 es,120,150" --hlsl 50 --msl 12 -o "$source.qsb" "$source"
    echo "$source.qsb"
done

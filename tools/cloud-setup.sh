#!/bin/bash
# 云端环境的设置脚本：把 Qt 6.12.0 和编译工具从 conda-forge 装到 /opt/velix-qt。
# 粘贴到 claude.ai 云端环境设置的「Setup script」里，或者在容器里直接 bash tools/cloud-setup.sh。
# (Qt 官方下载站被网络策略挡了，PyPI 和 conda-forge 能连，所以用 py-rattler 装 conda 包)
set -euo pipefail

PREFIX=/opt/velix-qt
if [ -x "$PREFIX/bin/qmake6" ] || [ -x "$PREFIX/bin/qmake" ]; then
  echo "Velix：$PREFIX 已经装好，跳过"
  exit 0
fi

# 固定版本：py-rattler 的函数参数在版本之间改过名
pip install -q "py-rattler==0.28.1"

python3 - <<'PY'
import asyncio
from rattler import solve, install, Platform, VirtualPackage

SPECS = [
    "qt6-main 6.12.0.*", "qt6-serialport", "qt6-multimedia", "libssh",
    "cxx-compiler", "c-compiler", "cmake", "ninja", "pkg-config",
    "libgl-devel", "libegl-devel",
]

async def main():
    records = await solve(
        ["conda-forge"],
        SPECS,
        platforms=[Platform.current(), Platform("noarch")],
        virtual_packages=VirtualPackage.detect(),  # 告诉求解器本机 glibc 版本等
    )
    await install(records, target_prefix="/opt/velix-qt", show_progress=False)

asyncio.run(main())
PY

echo "Velix：Qt 已装到 $PREFIX"

# Qt SerialBus(CAN 卡、虚拟 CAN)conda-forge 上没有：从 GitHub 拿同版本源码编进同一个前缀，失败也不影响别的
if [ ! -e "$PREFIX/lib/libQt6SerialBus.so" ]; then
  SRC=$(mktemp -d)
  if git clone -q --depth 1 --branch v6.12.0 https://github.com/qt/qtserialbus "$SRC/qtserialbus" \
     && PATH="$PREFIX/bin:$PATH" cmake -S "$SRC/qtserialbus" -B "$SRC/build" -G Ninja -DCMAKE_PREFIX_PATH="$PREFIX" \
          -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_BUILD_TYPE=Release -DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF > /dev/null \
     && PATH="$PREFIX/bin:$PATH" cmake --build "$SRC/build" -j8 > /dev/null && cmake --install "$SRC/build" > /dev/null; then
    echo "Velix：Qt SerialBus 已装好"
  else
    echo "Velix：Qt SerialBus 没装上(CAN 卡那一种连接方式不编，别的不受影响)"
  fi
  rm -rf "$SRC"
fi

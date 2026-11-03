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

#!/bin/bash
# 云端容器里编译 + 跑测试，只打印警告、错误和测试结果，省得整屏编译日志。
# 用法：
#   tools/build.sh              编译(增量)，不跑测试
#   tools/build.sh test         编译后跑全部测试
#   tools/build.sh test 协议名   编译后只跑名字匹配的测试(ctest -R)，比如 tools/build.sh test protocol
#   BUILD_DIR=build-asan CXXFLAGS_EXTRA="-fsanitize=address" tools/build.sh test terminal   开 AddressSanitizer
set -uo pipefail
cd "$(dirname "$0")/.."

QT_PREFIX=${QT_PREFIX:-/opt/velix-qt}
export PATH="$QT_PREFIX/bin:$PATH"
BUILD_DIR=${BUILD_DIR:-build}
LOG=$BUILD_DIR/build.log

if [ ! -d "$QT_PREFIX" ]; then
  echo "没有 $QT_PREFIX：先跑 bash tools/cloud-setup.sh，或通过 QT_PREFIX 指定已有工具链"; exit 1
fi

if [ ! -f "$BUILD_DIR/build.ninja" ]; then
  mkdir -p "$BUILD_DIR"
  cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_PREFIX_PATH="$QT_PREFIX" \
    -DCMAKE_C_COMPILER=x86_64-conda-linux-gnu-gcc -DCMAKE_CXX_COMPILER=x86_64-conda-linux-gnu-g++ \
    -DCMAKE_CXX_FLAGS="-Wall -Wextra ${CXXFLAGS_EXTRA:-}" \
    -DCMAKE_EXE_LINKER_FLAGS="${CXXFLAGS_EXTRA:-}" > "$BUILD_DIR/cmake.log" 2>&1 \
    || { tail -30 "$BUILD_DIR/cmake.log"; exit 1; }
  grep "Velix：" "$BUILD_DIR/cmake.log"   # 可选库没找到的提示
fi

cmake --build "$BUILD_DIR" -j4 > "$LOG" 2>&1
status=$?
# 只留警告 / 错误及其后两行上下文，最多 80 行
grep -E -A2 "(warning|error|Error)[: ]" "$LOG" | head -80
if [ $status -ne 0 ]; then echo "编译失败(完整日志 $LOG)"; exit $status; fi
nwarn=$(grep -c "warning:" "$LOG")
echo "编译通过，警告 $nwarn 条"

if [ "${1:-}" = "test" ]; then
  export QT_QPA_PLATFORM=offscreen
  cd "$BUILD_DIR"
  # ctest 结果先存进文件，退出码取 ctest 自己的(管道里 grep / tail 的不算)
  ctest ${2:+-R "$2"} --output-on-failure > ctest.log 2>&1
  status=$?
  grep -vE "^ +Start |  Passed " ctest.log | tail -40
  exit $status
fi

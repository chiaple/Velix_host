#!/bin/bash
set -eu
# 参数由 QProcess 单独传入，不拼进命令文本。
package=$1
target=$2
parent_pid=$3
work=$4
exec >>"$work/install.log" 2>&1
stage=''
backup="$work/previous.app"
moved=0
installed=0
cleanup() {
    code=$?
    trap - EXIT
    hdiutil detach "$work/mount" -quiet || true
    if [ "$code" -ne 0 ]; then
        if [ "$moved" -eq 1 ]; then
            [ "$installed" -eq 0 ] || rm -rf "$target"
            mv "$backup" "$target" || true
        fi
        open -n "$target" || true
        osascript -e 'display alert "Velix 更新未完成" message "已尝试恢复旧版本。请查看更新缓存中的 install.log，或手动安装。"' || true
    fi
    [ -z "$stage" ] || rm -rf "$stage"
    exit "$code"
}
trap cleanup EXIT
mkdir "$work/mount"
hdiutil attach "$package" -nobrowse -readonly -mountpoint "$work/mount"
source_app="$work/mount/Velix.app"
[ -x "$source_app/Contents/MacOS/Velix" ]
codesign --verify --deep --strict "$source_app"
stage=$(mktemp -d "$(dirname "$target")/.velix-update.XXXXXX")
ditto "$source_app" "$stage/Velix.app"
# 等旧进程退出并保存设置，最多两分钟；超时不替换仍在运行的程序。
for ((i=0; i<120; i++)); do
    kill -0 "$parent_pid" 2>/dev/null || break
    sleep 1
done
! kill -0 "$parent_pid" 2>/dev/null
# 备份放在同一卷上，避免跨卷移动失败。
mv "$target" "$stage/previous.app"
backup="$stage/previous.app"
moved=1
mv "$stage/Velix.app" "$target"
installed=1
open -n "$target"
# 保留旧版本，供手动回退。
mv "$backup" "$(dirname "$target")/.Velix-previous-$(date +%s).app"
moved=0

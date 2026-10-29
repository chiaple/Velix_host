# libvterm(第三方代码)

命令行「终端」模式用来解析 ANSI / VT100 控制码的库。原样拷贝，只有下面「本地修改」两处改动；升级时整个目录换掉，再把这两处改回去(新版本修了的话就不用)。

- 来源：https://github.com/neovim/libvterm(neovim 维护的 libvterm，原作者 Paul Evans)
- 版本：0.3.3，提交 934bc2fbf21800ac3458a499df8820ca5fb45fd3(2025-11-20)
- 协议：MIT(见同目录 LICENSE)，商用、闭源分发都可以，分发时带上 LICENSE
- 拷了哪些：`include/*.h`、`src/*.c`、`src/*.h`、`src/*.inc`、`src/encoding/*.inc`(.inc 是用 Perl 从 .tbl 生成好的，所以编译不需要 Perl)
- 怎么编：根目录 CMakeLists.txt 里的 `vterm` 静态库

## 本地修改

- `src/screen.c` 的 `resize_buffer()`：原版算不出改大小后的光标位置时 `abort()`(整个程序退出)。
  串口上的乱码(比如波形帧里的字节)能走到这里，改成把光标放回屏幕里(最后一行、第 0 列)。
  搜 `Velix local patch` 能找到。tst_terminal 的 `garbageAndResizeDoNotCrash` 覆盖这种情况
- `src/screen.c` 的 `resize_buffer()`：往上找"一整行从哪开始"时，原版条件是 `old_row >= 0`。
  屏幕第 0 行是续行(长行的前半截已经滚进历史)时，`old_row` 会变成 -1，下面读 `old_buffer` 越界：
  Linux 上碰巧不崩，Windows(MSVC)上直接崩溃。改成 `old_row > 0`，最多退到第 0 行。
  同样搜 `Velix local patch`。tst_terminal 的 `garbageAndResizeDoNotCrash` 用 20 个种子覆盖，
  不打补丁时在 AddressSanitizer 下当场报越界

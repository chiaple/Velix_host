# libvterm(第三方代码)

命令行「终端」模式用来解析 ANSI / VT100 控制码的库。原样拷贝，没有改动，升级时整个目录换掉。

- 来源：https://github.com/neovim/libvterm(neovim 维护的 libvterm，原作者 Paul Evans)
- 版本：0.3.3，提交 934bc2fbf21800ac3458a499df8820ca5fb45fd3(2025-11-20)
- 协议：MIT(见同目录 LICENSE)，商用、闭源分发都可以，分发时带上 LICENSE
- 拷了哪些：`include/*.h`、`src/*.c`、`src/*.h`、`src/*.inc`、`src/encoding/*.inc`(.inc 是用 Perl 从 .tbl 生成好的，所以编译不需要 Perl)
- 怎么编：根目录 CMakeLists.txt 里的 `vterm` 静态库

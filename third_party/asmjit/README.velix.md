# asmjit(第三方代码)

function 公式的 JIT：把公式的字节码翻译成本机机器码(x86-64、ARM64)。用法见 `src/data/formulajit.cpp`。原样拷贝，没有本地修改；升级时整个目录换掉。

- 来源：https://github.com/asmjit/asmjit
- 版本：提交 677a10b(2026-11-04，ABI v1_25)
- 协议：zlib(见同目录 LICENSE.md)，商用、闭源分发都可以，不要求在程序里注明
- 拷了哪些：`asmjit/`(全部源码)、`CMakeLists.txt`、`LICENSE.md`、`README.md`；测试(`asmjit-testing/`)、`db/`、`tools/` 没拷
- 怎么编：根目录 CMakeLists.txt 用 `add_subdirectory` 编成静态库，只开本机的后端，关掉 UJIT；网页版不编
- 头文件要 C++20：只有 `src/data/formulajit.cpp` 用 C++20 编译，其他代码照旧 C++17
- macOS：程序是本地签名、没开 Hardened Runtime，可执行内存不需要额外的 entitlement；
  以后要是开了 Hardened Runtime，要加 `com.apple.security.cs.allow-jit`，否则 JIT 申请不到内存会自动退回解释执行

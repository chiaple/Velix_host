# Velix 插件模板。复制这个文件夹开始写自己的插件：
#   1. 改 manifest.json 的 id(全局唯一，小写字母、数字、-、.)、名字、作者、权限
#   2. 改 src/ 里的代码，类型名(type())也改成自己的
#   3. 编译：cmake -S . -B build -DCMAKE_PREFIX_PATH=<Qt 的位置> && cmake --build build
#      编出插件库，同时在 build/ 里生成安装包 <id>-<平台>.vxplugin
#   4. 试用：Velix「设置」→「插件」打开「开发者模式」，把 build/ 加进开发文件夹，重新启动就加载了；
#      或者点「安装插件…」装 .vxplugin
#
# 插件要跟 Velix 用同一个 Qt 版本、同一种编译器编译(macOS：Qt 6.12.0 + clang；Windows：Qt 6.10.2 + MSVC 2022)，
# 不然加载不了。推到 GitHub 后 .github/workflows/build.yml 会同时编好两个系统的版本，合成一个安装包
cmake_minimum_required(VERSION 3.21)
project(my_velix_plugin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# SDK 的位置：默认是项目里的 velix-sdk/(把 SDK 的 include 和 cmake 两个文件夹复制进来)；
# 模板放在 Velix 源码的 sdk/template 里时直接用上一级
set(VELIX_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/velix-sdk" CACHE PATH "Velix 插件 SDK 的位置")
if(NOT EXISTS "${VELIX_SDK_DIR}/cmake/VelixPlugin.cmake" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/VelixPlugin.cmake")
    set(VELIX_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")
endif()
include("${VELIX_SDK_DIR}/cmake/VelixPlugin.cmake")

velix_add_plugin(my_velix_plugin
    SOURCES src/valuetile.cpp
    MANIFEST manifest.json)

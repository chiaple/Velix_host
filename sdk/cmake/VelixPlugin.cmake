# Velix 插件 SDK 的 CMake 辅助函数。在插件的 CMakeLists.txt 里：
#
#   include(path/to/sdk/cmake/VelixPlugin.cmake)
#   velix_add_plugin(led SOURCES ledplugin.cpp MANIFEST manifest.json)
#
# 编出插件库，同时在编译目录生成安装包 <id>-<平台>.vxplugin，用户在「设置」→「插件」→「安装插件…」装。
# 插件要跟上位机用同一个 Qt 版本编译
include_guard(GLOBAL)
set(VELIX_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")

# 本机平台名，跟上位机的 PluginPackage::currentPlatform() 一样
function(velix_platform out)
    if(APPLE)
        set(os macos)
        list(LENGTH CMAKE_OSX_ARCHITECTURES count)
        if(count GREATER 1)
            set(${out} macos-universal PARENT_SCOPE)
            return()
        elseif(count EQUAL 1)
            set(arch ${CMAKE_OSX_ARCHITECTURES})
        else()
            set(arch ${CMAKE_SYSTEM_PROCESSOR})
        endif()
    elseif(WIN32)
        set(os windows)
        set(arch ${CMAKE_SYSTEM_PROCESSOR})
    else()
        set(os linux)
        set(arch ${CMAKE_SYSTEM_PROCESSOR})
    endif()
    string(TOLOWER "${arch}" arch)
    if(arch STREQUAL "amd64" OR arch STREQUAL "x64")
        set(arch x86_64)
    elseif(arch STREQUAL "aarch64")
        set(arch arm64)
    endif()
    set(${out} ${os}-${arch} PARENT_SCOPE)
endfunction()

# 给已有的插件库目标加上打包：编完自动生成 .vxplugin
function(velix_package_plugin target)
    cmake_parse_arguments(VX "" "MANIFEST;OUTPUT_DIRECTORY" "" ${ARGN})
    if(NOT VX_MANIFEST)
        message(FATAL_ERROR "velix_package_plugin(${target})：要写 MANIFEST manifest.json")
    endif()
    get_filename_component(manifest "${VX_MANIFEST}" ABSOLUTE)
    file(READ "${manifest}" json)
    string(JSON id GET "${json}" id)
    velix_platform(platform)
    if(NOT VX_OUTPUT_DIRECTORY)
        set(VX_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    set(out "${VX_OUTPUT_DIRECTORY}/${id}-${platform}.vxplugin")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" "-DVX_MANIFEST=${manifest}" "-DVX_LIBRARY=$<TARGET_FILE:${target}>"
                "-DVX_PLATFORM=${platform}" "-DVX_OUT=${out}" -P "${VELIX_SDK_DIR}/cmake/pack_vxplugin.cmake"
        VERBATIM)
endfunction()

# 一步建好插件：MODULE 库、SDK 头文件、Qt、AUTOMOC、打包
function(velix_add_plugin target)
    cmake_parse_arguments(VX "" "MANIFEST" "SOURCES;QT_COMPONENTS" ${ARGN})
    if(NOT VX_QT_COMPONENTS)
        set(VX_QT_COMPONENTS Widgets)
    endif()
    find_package(Qt6 REQUIRED COMPONENTS ${VX_QT_COMPONENTS})
    add_library(${target} MODULE ${VX_SOURCES})
    target_include_directories(${target} PRIVATE "${VELIX_SDK_DIR}/include")
    foreach(component IN LISTS VX_QT_COMPONENTS)
        target_link_libraries(${target} PRIVATE Qt6::${component})
    endforeach()
    set_target_properties(${target} PROPERTIES AUTOMOC ON)
    # MSVC 默认按系统代码页读源文件：中文字符串会乱码
    target_compile_options(${target} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    if(VX_MANIFEST)
        velix_package_plugin(${target} MANIFEST "${VX_MANIFEST}")
    endif()
endfunction()

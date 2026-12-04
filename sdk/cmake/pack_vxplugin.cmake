# 生成 Velix 插件安装包(.vxplugin)。只用 CMake(3.19 以上)，各系统都能跑，不用装别的工具。
#
# 打包(一个平台)：
#   cmake -DVX_MANIFEST=manifest.json -DVX_LIBRARY=libled.dylib -DVX_PLATFORM=macos-arm64 \
#         -DVX_OUT=led-macos-arm64.vxplugin -P pack_vxplugin.cmake
# 合并(把各平台分别编出来的包合成一个，GitHub Actions 模板最后一步用)：
#   cmake "-DVX_MERGE=a.vxplugin;b.vxplugin" -DVX_OUT=led.vxplugin -P pack_vxplugin.cmake
cmake_minimum_required(VERSION 3.19)

if(NOT VX_OUT)
    message(FATAL_ERROR "要用 -DVX_OUT=... 指定输出文件")
endif()

if(VX_MERGE)
    set(result "")
    foreach(part IN LISTS VX_MERGE)
        file(READ "${part}" json)
        if(result STREQUAL "")
            set(result "${json}")
        else()
            string(JSON count LENGTH "${json}" binaries)
            math(EXPR last "${count} - 1")
            foreach(i RANGE ${last})
                string(JSON key MEMBER "${json}" binaries ${i})
                string(JSON value GET "${json}" binaries "${key}")
                string(JSON result SET "${result}" binaries "${key}" "${value}")
            endforeach()
        endif()
    endforeach()
    file(WRITE "${VX_OUT}" "${result}")
    return()
endif()

foreach(var VX_MANIFEST VX_LIBRARY VX_PLATFORM)
    if(NOT ${var})
        message(FATAL_ERROR "要用 -D${var}=... 指定")
    endif()
endforeach()

file(READ "${VX_MANIFEST}" manifest)
string(JSON id ERROR_VARIABLE problem GET "${manifest}" id)
if(problem OR NOT id MATCHES "^[a-z0-9][a-z0-9.-]*$")
    message(FATAL_ERROR "${VX_MANIFEST}：要写 id(只能用小写字母、数字、- 和 .)")
endif()
file(READ "${VX_LIBRARY}" data HEX)
get_filename_component(name "${VX_LIBRARY}" NAME)

set(binary "{}")
string(JSON binary SET "${binary}" file "\"${name}\"")
string(JSON binary SET "${binary}" encoding "\"hex\"")
string(JSON binary SET "${binary}" data "\"${data}\"")
set(package "{\"velixPlugin\": 1, \"binaries\": {}}")
string(JSON package SET "${package}" manifest "${manifest}")
string(JSON package SET "${package}" binaries "${VX_PLATFORM}" "${binary}")
file(WRITE "${VX_OUT}" "${package}")
message(STATUS "已生成 ${VX_OUT}")

cmake_minimum_required(VERSION 3.16)

project(VelixHost VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets SerialPort)

qt_standard_project_setup(REQUIRES 6.10)

qt_add_executable(appVelixHost
    src/main.cpp
    src/mainwindow.h
    src/mainwindow.cpp
    src/seriallink.h
    src/seriallink.cpp
    src/controlpanel.h
    src/controlpanel.cpp
    src/consolepanel.h
    src/consolepanel.cpp
    src/statuspanel.h
    src/statuspanel.cpp
)

# 源码里有中文字符串，MSVC 默认按本地编码(GBK)读源文件会乱码，强制按 UTF-8 读
if(MSVC)
    target_compile_options(appVelixHost PRIVATE /utf-8)
endif()

set_target_properties(appVelixHost PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

target_link_libraries(appVelixHost
    PRIVATE Qt6::Widgets Qt6::SerialPort
)

include(GNUInstallDirs)
install(TARGETS appVelixHost
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

cmake_minimum_required(VERSION 3.16)

project(VelixHost VERSION 0.15.5 LANGUAGES C CXX)  # C：third_party/libvterm 是 C 写的
# macOS 上还有一个 Objective-C++ 文件(src/ui/macwindow.mm，调系统原生的窗口接口)
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# EMSCRIPTEN：用 Qt for WebAssembly 编译成网页版(在浏览器里打开)。
# Qt 网页版没有 SerialPort 模块，串口换成什么都不做的替身(见 src/comm/wasm/ 和 serialsource_wasm.cpp)；单元测试也不编
# GuiPrivate：示波器显卡绘制用的 QRhi 在 Gui 的半公开部分，不用每次配置都提示「私有模块」
set(QT_NO_PRIVATE_MODULE_WARNING ON)
if(EMSCRIPTEN)
    find_package(Qt6 REQUIRED COMPONENTS Core Gui GuiPrivate Network Qml Widgets Svg)
else()
    find_package(Qt6 REQUIRED COMPONENTS Core Concurrent Gui GuiPrivate Network Qml Widgets SerialPort Svg Test)
endif()

# 可选的 Qt 模块：连接方式缺模块时不显示，加速和提示音缺模块时使用原有回退路径
#   WebSockets  → WebSocket 客户端
#   Multimedia  → 流程「提示音」步骤放声音(内置的和导入的音频文件)；没装就退回系统的"嘀"一声
#   SerialBus   → CAN 卡(PCAN、Vector、Kvaser、SocketCAN、虚拟 CAN……)
find_package(Qt6 QUIET OPTIONAL_COMPONENTS WebSockets Multimedia SerialBus)
#   libssh(不是 Qt 的，另外装：macOS 上 brew install libssh；Windows 上用 vcpkg 装，见 README) → SSH
#   Homebrew 装在 /opt/homebrew(M 芯片)或 /usr/local(Intel)，Qt Creator 启动的 CMake 不一定会去那里找，所以写明位置。
#   先按 libssh 自带的 CMake 配置文件找；找不到再直接找头文件和库文件，自己包成一个叫 ssh 的目标
find_package(libssh CONFIG QUIET HINTS /opt/homebrew /usr/local /opt/homebrew/opt/libssh /usr/local/opt/libssh)
if(NOT TARGET ssh)
    find_path(LIBSSH_INCLUDE_DIR libssh/libssh.h
              HINTS /opt/homebrew/include /usr/local/include /opt/homebrew/opt/libssh/include /usr/local/opt/libssh/include)
    find_library(LIBSSH_LIBRARY NAMES ssh
                 HINTS /opt/homebrew/lib /usr/local/lib /opt/homebrew/opt/libssh/lib /usr/local/opt/libssh/lib)
    if(LIBSSH_INCLUDE_DIR AND LIBSSH_LIBRARY)
        add_library(ssh UNKNOWN IMPORTED)
        set_target_properties(ssh PROPERTIES IMPORTED_LOCATION "${LIBSSH_LIBRARY}"
                                             INTERFACE_INCLUDE_DIRECTORIES "${LIBSSH_INCLUDE_DIR}")
    endif()
endif()
# 在 CMake 的输出里写一行，找没找到一眼看得出来(Qt Creator 在「概要信息」/「编译输出」里)
if(TARGET ssh)
    message(STATUS "Velix：找到 libssh，连接方式里会有 SSH")
else()
    message(STATUS "Velix：没找到 libssh，不编 SSH。macOS 上 brew install libssh，Windows 上用 vcpkg 装(见 README)，然后重新运行 CMake")
endif()
if(TARGET Qt6::WebSockets)
    message(STATUS "Velix：找到 Qt WebSockets，连接方式里会有 WebSocket")
else()
    message(STATUS "Velix：没找到 Qt WebSockets，不编 WebSocket(Qt 安装器 Additional Libraries 里可以装)")
endif()
if(TARGET Qt6::SerialBus)
    message(STATUS "Velix：找到 Qt SerialBus，连接方式里会有 CAN 卡(PCAN / Vector / SocketCAN……)")
else()
    message(STATUS "Velix：没找到 Qt SerialBus，不编 CAN 卡(Qt 安装器 Additional Libraries 里可以装；SLCAN 适配器不受影响)")
endif()
if(TARGET Qt6::Multimedia)
    message(STATUS "Velix：找到 Qt Multimedia，提示音能放声音文件")
else()
    message(STATUS "Velix：没找到 Qt Multimedia，提示音只能用系统的「嘀」一声(Qt 安装器 Additional Libraries 里可以装)")
endif()

qt_standard_project_setup(REQUIRES 6.10)

# 源码里有中文字符串，MSVC 默认按本地编码(GBK)读源文件会乱码，强制按 UTF-8 读
if(MSVC)
    add_compile_options(/utf-8)
endif()

# ---------- 核心库：通信、协议解析、数据中心、分析计算 ----------
# 不含任何界面代码，界面程序和单元测试都链接它
# ---------- 第三方：libvterm(终端解析，MIT 协议) ----------
# 命令行的「终端」模式用它解析设备发来的 ANSI / VT100 控制码(颜色、光标、清屏……)。
# 源码直接放在 third_party/libvterm(来源和版本见那里的 README.velix.md)，各平台打包都不用另外安装
add_library(vterm STATIC
    third_party/libvterm/src/encoding.c
    third_party/libvterm/src/keyboard.c
    third_party/libvterm/src/mouse.c
    third_party/libvterm/src/parser.c
    third_party/libvterm/src/pen.c
    third_party/libvterm/src/screen.c
    third_party/libvterm/src/state.c
    third_party/libvterm/src/unicode.c
    third_party/libvterm/src/vterm.c
)
target_include_directories(vterm PUBLIC third_party/libvterm/include)
set_target_properties(vterm PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
# 别人的代码，警告不归我们管：关掉，免得混在我们自己的警告里
if(MSVC)
    target_compile_options(vterm PRIVATE /w)
else()
    target_compile_options(vterm PRIVATE -w)
endif()

qt_add_library(velixcore STATIC
    src/data/safeconfigfile.cpp
    src/data/safeconfigfile.h
    src/comm/datasource.h
    src/comm/serialsource.h
    src/comm/serialoptions.h
    src/comm/serialoptions.cpp
    src/comm/tcpclientsource.h
    src/comm/tcpclientsource.cpp
    src/comm/tcpserversource.h
    src/comm/tcpserversource.cpp
    src/comm/udpsource.h
    src/comm/udpsource.cpp
    src/comm/recording.h
    src/comm/recording.cpp
    src/comm/replaysource.h
    src/comm/replaysource.cpp
    src/comm/remotevelixsource.h
    src/comm/remotevelixsource.cpp
    src/comm/csvsource.h
    src/comm/csvsource.cpp
    src/comm/mqttcodec.h
    src/comm/mqttcodec.cpp
    src/comm/mqttsource.h
    src/comm/mqttsource.cpp
    src/comm/simulatedsource.h
    src/comm/simulatedsource.cpp
    src/comm/protocolparser.h
    src/comm/imageframe.h
    src/comm/imageframe.cpp
    src/comm/imageframeparser.h
    src/comm/imageframeparser.cpp
    src/comm/justfloatparser.h
    src/comm/justfloatparser.cpp
    src/comm/textlineparser.h
    src/comm/textlineparser.cpp
    src/comm/customprotocol.h
    src/comm/customprotocol.cpp
    src/comm/serverbridge.h
    src/comm/serverbridge.cpp
    src/comm/canbus.h
    src/comm/canbus.cpp
    src/comm/canprotocols.h
    src/comm/canprotocols.cpp
    src/comm/elfsymbols.h
    src/comm/elfsymbols.cpp
    src/comm/pluginprotocol.h
    src/comm/pluginprotocol.cpp
    src/data/pluginregistry.h
    src/data/pluginregistry.cpp
    sdk/include/velix/velixprotocol.h
    sdk/include/velix/velixprocessor.h
    src/comm/dbc.h
    src/comm/dbc.cpp
    src/comm/candecoder.h
    src/comm/candecoder.cpp
    src/comm/slcansource.h
    src/comm/slcansource.cpp
    src/comm/checksum.h
    src/comm/checksum.cpp
    src/comm/modbus.h
    src/comm/modbus.cpp
    src/comm/modbussource.h
    src/comm/modbussource.cpp
    src/comm/modbuscommand.h
    src/comm/modbuscommand.cpp
    src/comm/customprotocolstore.h
    src/comm/customprotocolstore.cpp
    src/comm/customprotocolexamples.h
    src/comm/customprotocolexamples.cpp
    src/comm/protocolcodegen.h
    src/comm/protocolcodegen.cpp
    src/comm/recordingframes.h
    src/comm/recordingframes.cpp
    src/comm/streamdecoder.h
    src/comm/appupdater.h
    src/comm/appupdater.cpp
    src/comm/updatechecker.h
    src/comm/updatechecker.cpp
    src/comm/streamdecoder.cpp
    src/comm/filetransfer.h
    src/comm/filetransfer.cpp
    src/comm/xmodem.h
    src/comm/xmodem.cpp
    src/comm/stm32isp.h
    src/comm/stm32isp.cpp
    src/comm/programmer.h
    src/comm/programmer.cpp
    src/comm/simulatedbootloader.h
    src/comm/simulatedbootloader.cpp
    src/data/ringbuffer.h
    src/data/channelstore.h
    src/data/channelstore.cpp
    src/data/channelsender.h
    src/data/channelsender.cpp
    src/data/csvexport.h
    src/data/frametime.h
    src/data/scriptwatchdog.h
    src/data/scriptwatchdog.cpp
    src/data/frametime.cpp
    src/data/commandloop.h
    src/data/commandloop.cpp
    src/data/csvexport.cpp
    src/data/channelprofiles.h
    src/data/channelprofiles.cpp
    src/data/mdfexport.h
    src/data/mdfexport.cpp
    src/data/logfile.h
    src/data/logfile.cpp
    src/data/applog.h
    src/data/applog.cpp
    src/data/plugincrashguard.h
    src/data/plugincrashguard.cpp
    src/data/pluginpackage.h
    src/data/pluginpackage.cpp
    src/data/language.h
    src/data/language.cpp
    src/data/functiongraph.h
    src/data/signalops.h
    src/data/functionscript.h
    src/data/functiongraph.cpp
    src/data/signalops.cpp
    src/data/functionscript.cpp
    src/data/perfmonitor.h
    src/data/perfmonitor.cpp
    src/data/csvimport.h
    src/data/csvimport.cpp
    src/data/functiondefinition.h
    src/data/functiondefinition.cpp
    src/data/functionmanager.h
    src/data/functionmanager.cpp
    src/data/edgetrigger.h
    src/data/edgetrigger.cpp
    src/data/csvstream.h
    src/data/csvstream.cpp
    src/data/framelog.h
    src/data/framelog.cpp
    src/data/timewindow.h
    src/data/scrollclock.h
    src/data/scrollclock.cpp
    src/data/timewindow.cpp
    src/data/frameratemeter.h
    src/data/frameratemeter.cpp
    src/data/gridplacement.h
    src/data/gridplacement.cpp
    src/data/modelmesh.h
    src/data/modelmesh.cpp
    src/data/commandstore.h
    src/data/commandstore.cpp
    src/data/hexvalue.h
    src/data/hexvalue.cpp
    src/data/filestore.h
    src/data/filestore.cpp
    src/data/checksumbatch.h
    src/data/checksumbatch.cpp
    src/data/pagetemplatestore.cpp
    src/data/pagetemplatestore.h
    src/data/terminalscreen.h
    src/data/terminalscreen.cpp
    src/data/configbundle.h
    src/data/configbundle.cpp
    src/data/commandregistry.h
    src/data/commandregistry.cpp
    src/analysis/threephase.h
    src/analysis/threephase.cpp
    src/analysis/rotorangle.h
    src/analysis/rotorangle.cpp
    src/analysis/measure.h
    src/analysis/measure.cpp
    src/analysis/arraygrid.h
    src/analysis/arraygrid.cpp
    src/analysis/binning.h
    src/analysis/binning.cpp
    src/analysis/frequencyresponse.h
    src/analysis/frequencyresponse.cpp
    src/analysis/measuredresponse.cpp src/analysis/measuredresponse.h
    src/analysis/harmonicdecomposition.cpp
    src/analysis/harmonicdecomposition.h
    src/analysis/spectrum.h
    src/analysis/imagecontour.cpp
    src/analysis/imagecontour.h
    src/analysis/spectrum.cpp
    src/analysis/axissmoother.h
    src/analysis/axissmoother.cpp
    src/analysis/attitudemath.h
    src/analysis/attitudemath.cpp
    src/analysis/model3dmath.h
    src/analysis/model3dmath.cpp
    src/automation/extractor.h
    src/automation/extractor.cpp
    src/automation/condition.h
    src/automation/condition.cpp
    src/automation/check.h
    src/automation/check.cpp
    src/automation/rule.h
    src/automation/rule.cpp
    src/automation/bytepattern.h
    src/automation/recordfile.h
    src/automation/recordfile.cpp
    src/automation/bytepattern.cpp
    src/automation/flow.h
    src/automation/flow.cpp
    src/automation/flowcode.h
    src/automation/flowcode_format.cpp
    src/automation/flowcode_parse.cpp
    src/automation/flowvalidator.h
    src/automation/flowvalidator.cpp
    src/automation/flowrunner.h
    src/automation/flowrunner.cpp
    src/automation/flowrunner_files.cpp
    src/automation/flowrunner_modbus.cpp
    src/automation/automationstore.h
    src/automation/choiceapi.cpp src/automation/choiceapi.h
    src/automation/automationstore.cpp
    src/automation/profilestore.h
    src/automation/profilestore.cpp
    src/automation/flowreport.h
    src/automation/flowreport.cpp
    src/automation/describe.h
    src/automation/describe.cpp
    src/automation/variables.h
    src/automation/variables.cpp
    src/ai/aiconfig.h
    src/ai/aiconfig.cpp
    src/ai/secretstore.h
    src/ai/secretstore.cpp
    src/data/remoteconnections.h
    src/data/remoteconnections.cpp
    src/data/userdirectory.h
    src/data/userdirectory.cpp
    src/data/remotefoldersync.h
    src/data/remotefoldersync.cpp
    src/data/remotefileops.h
    src/data/remotefileops.cpp
    src/data/fileareaops.h
    src/data/fileareaops.cpp
    src/comm/remotefs.h
    src/comm/remotefs.cpp
    src/comm/ftpremote.h
    src/comm/ftpremote.cpp
    src/comm/smbremote.h
    src/comm/smbremote.cpp
    src/comm/oauth.h
    src/comm/oauth.cpp
    src/comm/cloudfs.h
    src/comm/cloudfs.cpp
    src/ai/aiclient.h
    src/ai/aiclient.cpp
    src/ai/agenttools.h
    src/ai/agenttools.cpp
    src/ai/mcpbridge.h
    src/ai/mcpbridge.cpp
    src/ai/conversationstore.h
    src/ai/conversationstore.cpp
)

# PUBLIC：链接 velixcore 的目标也能 #include "comm/xxx.h"，也自动链接这些 Qt 模块
if(NOT EMSCRIPTEN)
    qt_add_resources(velixcore "remote_shell" PREFIX "/remote" BASE relay FILES relay/index.html)
endif()
target_include_directories(velixcore PUBLIC src sdk/include)  # sdk/include：协议、信号处理插件的公开接口
target_link_libraries(velixcore PRIVATE vterm)  # 终端屏幕(TerminalScreen)用；头文件里不露 libvterm，所以 PRIVATE
target_link_libraries(velixcore PRIVATE ${CMAKE_DL_LIBS})  # dladdr：插件崩溃检测认出崩在哪个库
# AI 助手的 API Key 存进系统凭据库(src/ai/secretstore.cpp)：Windows 凭据管理器在 advapi32，macOS 钥匙串在 Security
if(WIN32)
    # mpr：文件区的 SMB 在线位置用 WNetAddConnection2 登录共享(src/comm/smbremote.cpp)
    target_link_libraries(velixcore PRIVATE advapi32 mpr)
elseif(APPLE)
    target_link_libraries(velixcore PRIVATE "-framework Security" "-framework CoreFoundation")
endif()
if(EMSCRIPTEN)
    # 替身头文件 <QSerialPort> / <QSerialPortInfo> 放在 src/comm/wasm/，只有网页版加进搜索路径
    target_sources(velixcore PRIVATE src/comm/serialsource_wasm.cpp)
    target_include_directories(velixcore PUBLIC src/comm/wasm)
    target_link_libraries(velixcore PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml)
else()
    target_sources(velixcore PRIVATE src/comm/serialsource.cpp)
    # J-Link RTT：运行时加载 SEGGER 的库(QLibrary)、后台线程读，网页版没有这两样
    target_sources(velixcore PRIVATE src/comm/rttsource.h src/comm/rttsource.cpp
                                     src/comm/memorysource.h src/comm/memorysource.cpp)  # 调试器变量也走 J-Link
    target_compile_definitions(velixcore PUBLIC VELIX_HAS_RTT)
    target_link_libraries(velixcore PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::SerialPort)
endif()

# 可选模块：找到了就把对应的数据源编进来，并定义 VELIX_HAS_xxx，界面那边据此决定登不登记这种连接方式
if(TARGET Qt6::WebSockets)
    set(VELIX_OFFICIAL_RELAY_URL "" CACHE STRING "Official Velix relay HTTPS origin")
    set_property(SOURCE src/ai/mcpbridge.cpp APPEND PROPERTY COMPILE_DEFINITIONS VELIX_OFFICIAL_RELAY_URL="${VELIX_OFFICIAL_RELAY_URL}")
    set_property(SOURCE src/comm/relaychannel.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher")
    target_sources(velixcore PRIVATE src/comm/websocketsource.h src/comm/websocketsource.cpp
        src/comm/relaychannel.h src/comm/relaychannel.cpp third_party/monocypher/monocypher.c)
    target_link_libraries(velixcore PUBLIC Qt6::WebSockets)
    target_compile_definitions(velixcore PUBLIC VELIX_HAS_WEBSOCKETS)
endif()
if(TARGET Qt6::SerialBus)
    target_sources(velixcore PRIVATE src/comm/canbussource.h src/comm/canbussource.cpp)
    target_link_libraries(velixcore PUBLIC Qt6::SerialBus)
    target_compile_definitions(velixcore PUBLIC VELIX_HAS_SERIALBUS)
endif()
if(TARGET ssh)
    target_sources(velixcore PRIVATE src/comm/sshsource.h src/comm/sshsource.cpp src/comm/sftpremote.h src/comm/sftpremote.cpp)
    target_link_libraries(velixcore PUBLIC ssh)
    target_compile_definitions(velixcore PUBLIC VELIX_HAS_LIBSSH)
endif()

# ---------- 界面程序 ----------
qt_add_executable(appVelixHost
    src/main.cpp
    src/ui/stallwatchapplication.cpp src/ui/stallwatchapplication.h
    src/ui/mainwindow.h
    src/ui/mainwindow.cpp
    src/ui/mainwindow_dataflow.cpp
    src/ui/mainwindow_config.cpp
    src/ui/mainwindow_transfer.cpp
    src/ui/mainwindow_connection.cpp
    src/ui/mainwindow_recording.cpp
    src/ui/mainwindow_agent.cpp
    src/ui/mainwindow_commands.cpp
    src/ui/folderchooser.cpp src/ui/folderchooser.h
    src/ui/variableprompt.h
    src/ui/variableprompt.cpp
    src/ui/mainwindow_channelsend.cpp
    src/ui/ambientrenderer.cpp src/ui/ambientrenderer.h
    src/ui/consolepanel.h
    src/ui/consolepanel.cpp
    src/ui/loglevel.h
    src/ui/loglevel.cpp
    src/ui/channellistmodel.h
    src/ui/channellistmodel.cpp
    src/ui/channelpanel.h
    src/ui/channelpanel.cpp
    src/ui/virtualchannelgrapheditor.h
    src/ui/virtualchannelgrapheditor.cpp
    src/ui/functiondialog.h
    src/ui/functiondialog.cpp
    src/ui/codeeditor.h
    src/ui/codeeditor.cpp
    src/ui/flowcodehighlighter.h
    src/ui/flowcodehighlighter.cpp
    src/ui/rotortile.h
    src/ui/rotortile.cpp
    src/ui/plugintile.h
    src/ui/plugintile.cpp
    src/ui/settingsformdialog.h
    src/ui/settingsformdialog.cpp
    src/ui/localmediaserver.h
    src/ui/localmediaserver.cpp
    src/ui/unsupportedtile.h
    src/ui/unsupportedtile.cpp
    src/ui/pluginmanager.h
    src/ui/pluginmanager.cpp
    sdk/include/velix/velixplugin.h
    src/ui/shortcutdialog.h
    src/ui/shortcutdialog.cpp
    src/ui/shortcuts.h
    src/ui/shortcuts.cpp
    src/ui/settingsdialog.h
    third_party/qrcodegen/qrcodegen.c
    third_party/qrcodegen/qrcodegen.h
    src/ui/settingsdialog.cpp
    src/ui/pluginpackagepanel.h
    src/ui/pluginpackagepanel.cpp
    src/ui/helptext.h
    src/ui/helptext.cpp
    src/ui/waveformview.h
    src/ui/displayframeclock.cpp src/ui/displayframeclock.h
    src/ui/columnraster.cpp src/ui/columnraster.h
    src/ui/waveformview.cpp
    src/ui/waveformgpulayer.cpp src/ui/waveformgpulayer.h
    src/ui/waveformview_overlays.cpp src/ui/waveformview_p.h
    src/ui/plotstyle.h
    src/ui/plotvalue.h
    src/ui/triggerdialog.h
    src/ui/triggerdialog.cpp
    src/ui/spectrumview.h
    src/ui/spectrumview.cpp
    src/ui/latestcomputation.h
    src/ui/plotexport.cpp src/ui/plotexport.h
    src/ui/tile.h
    src/ui/tile.cpp
    src/ui/tilecanvas.h
    src/ui/tilecanvas.cpp
    src/ui/harmonicpanel.cpp
    src/ui/harmonicpanel.h
    src/ui/waveformtile.h
    src/ui/waveformtile.cpp
    src/ui/buttontile.h
    src/ui/buttontile.cpp
    src/ui/arraytile.h
    src/ui/arraytile.cpp
    src/ui/barstile.h
    src/ui/barstile.cpp
    src/ui/channelchecklist.h
    src/ui/channelchecklist.cpp
    src/ui/heatmaptile.h
    src/ui/heatmaptile.cpp
    src/ui/feedtile.h
    src/ui/feedtile.cpp
    src/ui/particletile.h
    src/ui/particletile.cpp
    src/ui/screenstyle.h
    src/ui/parametertile.h
    src/ui/parametertile.cpp
    src/ui/glass.h
    src/ui/glass.cpp
    src/ui/joysticktile.h
    src/ui/joysticktile.cpp
    src/ui/waterfalltile.h
    src/ui/waterfalltile.cpp
    src/ui/frameinspectortile.h
    src/ui/frameinspectortile.cpp
    src/ui/knobtile.h
    src/ui/knobtile.cpp
    src/ui/selecttile.h
    src/ui/selecttile.cpp
    src/ui/switchtile.h
    src/ui/switchtile.cpp
    src/ui/switchview.h
    src/ui/switchview.cpp
    src/ui/slidertile.h
    src/ui/controlfeedback.h
    src/ui/slidertile.cpp
    src/ui/numbertile.h
    src/ui/numbertile.cpp
    src/ui/variablecompleter.h
    src/ui/variablecompleter.cpp
    src/ui/flowstatustile.h
    src/ui/flowstatustile.cpp
    src/ui/indicatortile.h
    src/ui/indicatortile.cpp
    src/ui/statictile.h
    src/ui/statictile.cpp
    src/ui/channelprofilesdialog.h
    src/ui/channelprofilesdialog.cpp
    src/ui/consoletile.h
    src/ui/consoletile.cpp
    src/ui/serialassistanttile.h
    src/ui/serialassistanttile.cpp
    src/ui/sendmenus.h
    src/ui/sendmenus.cpp
    src/ui/valuetile.h
    src/ui/valuetile.cpp
    src/ui/gaugearc.h
    src/ui/gaugetile.h
    src/ui/gaugetile.cpp
    src/ui/attitudetile.h
    src/ui/attitudetile.cpp
    src/ui/model3dgpurenderer.h
    src/ui/model3dgpurenderer.cpp
    src/ui/bodetile.cpp
    src/ui/bodetile.h
    src/ui/contourtile.cpp
    src/ui/contourtile.h
    src/ui/imagetile.h
    src/ui/imagetile.cpp
    src/ui/xytile.h
    src/ui/xytile.cpp
    src/ui/trajectorytile.h
    src/ui/trajectorytile.cpp
    src/ui/enumtile.h
    src/ui/enumtile.cpp
    src/ui/splashscreen.h
    src/ui/splashscreen.cpp
    src/ui/lineending.h
    src/ui/lineending.cpp
    src/ui/workspace.h
    src/ui/workspace.cpp
    src/ui/undoshortcuts.h
    src/ui/pageclosecommand.cpp src/ui/pageclosecommand.h
    src/ui/tilecatalogdialog.cpp src/ui/tilecatalogdialog.h
    src/ui/tileusage.cpp src/ui/tileusage.h
    src/ui/timelinebar.h
    src/ui/timelinebar.cpp
    src/ui/timelineslider.h
    src/ui/timelineslider.cpp
    src/ui/smoothing.h
    src/ui/smoothing.cpp
    src/ui/logsettings.h
    src/ui/logsettings.cpp
    src/ui/logviewerdialog.h
    src/ui/logviewerdialog.cpp
    src/ui/connectionpopover.h
    src/ui/connectionpopover.cpp
    src/ui/commandpalette.h
    src/ui/commandpalette.cpp
    src/ui/overlayscrollbar.h
    src/ui/overlayscrollbar.cpp
    src/ui/sidebar.h
    src/ui/sidebar.cpp
    src/ui/revealhover.h
    src/ui/revealhover.cpp
    src/ui/agentpanel.h
    src/ui/agentpanel.cpp src/ui/agentcodeblock.cpp src/ui/agentcodeblock.h
    src/ui/commandpanel.h
    src/ui/commandpanel.cpp
    src/ui/modbuscommandeditor.h
    src/ui/modbuscommandeditor.cpp
    src/ui/flowpanel.h
    src/ui/flowpanel.cpp
    src/ui/flowpanel_variables.cpp
    src/ui/flowpanel_profiles.cpp
    src/ui/jsontext.h
    src/ui/jsontext.cpp
    src/ui/filepanel.h
    src/ui/filepanel.cpp
    src/ui/filepanel_linked.cpp
    src/ui/filepanel_source.cpp
    src/ui/remotebrowserdialog.h
    src/ui/remotebrowserdialog.cpp
    src/ui/transferoptionseditor.h
    src/ui/transferoptionseditor.cpp
    src/ui/flowdialog.h
    src/ui/flowdialog.cpp
    src/ui/ruledialog.h
    src/ui/ruledialog.cpp
    src/ui/stepdialog.h
    src/ui/stepdialog.cpp
    src/ui/filescopeeditor.h
    src/ui/filescopeeditor.cpp
    src/ui/matcheditor.h
    src/ui/matcheditor.cpp
    src/ui/checkgroupeditor.h
    src/ui/checkgroupeditor.cpp
    src/ui/variablebutton.h
    src/ui/variablebutton.cpp
    src/ui/soundplayer.h
    src/ui/soundplayer.cpp
    src/ui/terminalview.h
    src/ui/terminalview.cpp
    src/ui/theme.h
    src/ui/nativeclip.cpp
    src/ui/nativeclip.h
    src/ui/videotile.h
    src/ui/videotile.cpp
    src/ui/videosubtitles.cpp src/ui/videosubtitles.h
    src/ui/filebrowsertile.h
    src/ui/filebrowsertile.cpp
    src/ui/filebrowserdelegate.h
    src/ui/filebrowserdelegate.cpp
    src/ui/breadcrumb.h
    src/ui/breadcrumb.cpp
    src/ui/checksumwindow.h
    src/ui/checksumwindow.cpp
    src/ui/checksumsettingseditor.h
    src/ui/checksumsettingseditor.cpp
    src/ui/thumbnailcache.h
    src/ui/thumbnailcache.cpp
    src/ui/theme.cpp
    src/ui/standardbuttontext.h
    src/ui/standardbuttontext.cpp
    src/ui/elidedlabel.h
    src/ui/elidedlabel.cpp
    src/ui/appearancedialog.h
    src/ui/appearancedialog.cpp
    src/ui/imagecropdialog.h
    src/ui/imagecropdialog.cpp
    src/ui/imageeffects.h
    src/ui/imageeffects.cpp
    src/ui/configdialog.h
    src/ui/configdialog.cpp
    src/ui/csvexportdialog.h
    src/ui/csvexportdialog.cpp
    src/ui/glowbutton.h
    src/ui/glowbutton.cpp
    src/ui/glowfader.h
    src/ui/glowfader.cpp
    src/ui/customprotocoldialog.h
    src/ui/customprotocoldialog.cpp
    src/ui/customprotocoldialog_ui.cpp
    src/ui/customprotocoldialog_parsetest.cpp
    src/ui/customprotocoldialog_parts.h
    src/ui/connection/connectionpanel.h
    src/ui/connection/serialpanel.h
    src/ui/connection/serialpanel.cpp
    src/ui/connection/simulatedpanel.h
    src/ui/connection/simulatedpanel.cpp
    src/ui/connection/networkpanels.h
    src/ui/connection/networkpanels.cpp
    src/ui/connection/replaypanel.h
    src/ui/connection/replaypanel.cpp
    src/ui/connection/remotevelixpanel.h
    src/ui/connection/remotevelixpanel.cpp
    src/ui/connection/csvpanel.h
    src/ui/connection/csvpanel.cpp
    src/ui/connection/mqttpanel.h
    src/ui/connection/mqttpanel.cpp
    src/ui/connection/modbuspanel.h
    src/ui/connection/modbuspanel.cpp
    src/ui/connection/modbusregisters.cpp
    src/ui/connection/canpanel.h
    src/ui/connection/canpanel.cpp
)

# 插件接口的公开头文件(sdk/include/velix/velixplugin.h)：插件开发者只拿这一个头文件
target_include_directories(appVelixHost PRIVATE sdk/include third_party/qrcodegen)

# J-Link RTT 的连接面板：网页版没有 RTT 数据源(见上面 velixcore 的 VELIX_HAS_RTT)
if(NOT EMSCRIPTEN)
    target_sources(appVelixHost PRIVATE src/ui/connection/rttpanel.h src/ui/connection/rttpanel.cpp
                                        src/ui/connection/memorypanel.h src/ui/connection/memorypanel.cpp)
endif()

# 样式表、配色表和图标编进程序里，代码里用 ":/style/theme.qss" 这样的路径读取
set(VELIX_VIDEO_ICONS
    src/style/video-play.svg
    src/style/video-pause.svg
    src/style/video-prev.svg
    src/style/video-next.svg
    src/style/video-loop.svg
    src/style/video-back.svg
    src/style/video-go.svg
    src/style/video-folder.svg
    src/style/video-mirror.svg
    src/style/video-fit.svg
    src/style/video-ratio.svg
    src/style/video-camera.svg
    src/style/video-subtitles.svg
    src/style/video-volume.svg
    src/style/video-muted.svg
)
qt_add_resources(appVelixHost "theme"
    PREFIX "/"
    BASE src
    FILES
        src/style/theme.qss
        src/style/colors.json
        src/style/chevron-down.svg
        src/style/chevron-up.svg
        src/style/chevrons-left.svg
        src/style/chevrons-right.svg
        src/style/close.svg
        src/style/check.svg
        src/style/history.svg
        src/style/settings.svg
        src/style/more.svg
        src/style/plus.svg
        src/style/compose.svg
        src/style/copy.svg
        src/style/reset.svg
        src/style/arrow-up.svg
        src/style/arrow-down.svg
        src/style/channels.svg
        src/style/commands.svg
        src/style/automation.svg
        src/style/files.svg
        src/style/file.svg
        src/style/cloud.svg
        src/style/link.svg
        src/style/star.svg
        src/style/star-filled.svg
        src/style/folder.svg
        src/style/view-grid.svg
        src/style/view-list.svg
        ${VELIX_VIDEO_ICONS}
)

# 窗口里用的图标(窗口标题栏、工具栏左上角的标志、启动画面的大 logo)，代码里用 ":/icon/app-icon.png" 这样的路径读取
qt_add_resources(appVelixHost "icon"
    PREFIX "/"
    BASE assets
    FILES
        assets/icon/app-icon.png
        assets/icon/source.png
)

# 界面翻译表(中文原文 → 英文)，「设置 → 常规 → 语言」选 English 时用。tools/i18n.py 从源码更新
qt_add_resources(appVelixHost "i18n"
    PREFIX "/"
    BASE assets
    FILES
        assets/i18n/en.json
)

# 第一次打开时的默认配置(跟「配置 → 导出」的 .velix 同一个格式)，代码里用 ":/defaults/default.velix" 读取。
# 现在只用其中的外观部分：用户还没改过外观时用它
# 显卡绘制的着色器（示波器 / 3D 姿态；tools/build-shaders.sh 生成，代码里用 ":/shaders/xxx.qsb" 读取）
qt_add_resources(appVelixHost "shaders"
    PREFIX "/"
    BASE assets
    FILES
        assets/shaders/waveformquad.vert.qsb
        assets/shaders/waveformquad.frag.qsb
        assets/shaders/waveformresolve.frag.qsb
        assets/shaders/waveformgrid.vert.qsb
        assets/shaders/waveformgrid.frag.qsb
        assets/shaders/waveformcurve.vert.qsb
        assets/shaders/waveformcurve.frag.qsb
        assets/shaders/model3d.vert.qsb
        assets/shaders/model3d.frag.qsb
)

qt_add_resources(appVelixHost "defaults"
    PREFIX "/"
    BASE assets
    FILES
        assets/defaults/default.velix
        assets/defaults/airchico.json
)

# 示例页面模板：「工作台」→「从模板新建页面」。代码里列 ":/templates/" 下的文件，按文件名排序
qt_add_resources(appVelixHost "templates"
    PREFIX "/"
    BASE assets
    FILES
        assets/templates/01-demo.json
        assets/templates/02-scope.json
        assets/templates/03-pid.json
        assets/templates/04-remote.json
        assets/templates/05-protocol.json
        assets/templates/06-attitude.json
        assets/templates/07-screen.json
        assets/templates/08-array.json
        assets/templates/09-video.json
        assets/templates/10-control.json
        assets/templates/11-harmonics.json
        assets/templates/12-console.json
        assets/templates/13-firmware-upgrade.json
)

# 内置提示音(assets/sounds/gen_sounds.py 生成)，代码里用 ":/sounds/done.wav" 这样读取
qt_add_resources(appVelixHost "sounds"
    PREFIX "/"
    BASE assets
    FILES
        assets/sounds/done.wav
        assets/sounds/error.wav
        assets/sounds/notice.wav
        assets/sounds/alarm.wav
        assets/sounds/chime.wav
)

# 流程 JSON 格式说明：中文版给人看(「格式说明」窗口)，英文精简版 + JSON Schema 给 AI(「复制给 AI」时连同当前配置一起复制)。
# 代码里用 ":/docs/文件名" 读取
qt_add_resources(appVelixHost "docs"
    PREFIX "/"
    FILES
        docs/automation-json-reference.md
        docs/automation-ai-spec.md
        docs/automation.schema.json
)

# 应用程序图标(Dock、Finder、任务栏)，由操作系统读取，不走 Qt 的资源系统，
# 图标文件由 assets/icon/gen_icons.py 生成
if(APPLE)
    set(app_icon "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/velix.icns")
    # 打包时把 icns 复制到 Velix.app/Contents/Resources/ 里
    set_source_files_properties(${app_icon} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(appVelixHost PRIVATE ${app_icon})
    set_target_properties(appVelixHost PROPERTIES MACOSX_BUNDLE_ICON_FILE velix.icns)

    # macOS 原生窗口设置(标题栏不画窗口名)：Objective-C++ 写的(开头打开了 OBJCXX 语言)，要链接 AppKit
    target_sources(appVelixHost PRIVATE src/ui/macwindow.h src/ui/macwindow.mm)
    target_sources(appVelixHost PRIVATE src/ui/macaudio.mm src/ui/macaudio.h src/ui/macaudiofile.h src/ui/audiopipeline.h)
    set_source_files_properties(src/ui/macaudio.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(appVelixHost PRIVATE "-framework AppKit" "-framework AudioToolbox" "-weak_framework ScreenCaptureKit" "-framework CoreMedia")
endif()
if(NOT APPLE)
    if(WIN32)
        target_sources(appVelixHost PRIVATE assets/icon/velix.rc)
        # Windows 11 的窗口毛玻璃(亚克力)：调 DWM 的接口，要链接 dwmapi(系统自带的库)
        target_sources(appVelixHost PRIVATE src/ui/winwindow.h src/ui/winwindow.cpp)
        target_sources(appVelixHost PRIVATE src/ui/winaudio.cpp src/ui/winaudio.h src/ui/winaudiofile.h src/ui/audiopipeline.h)
        target_link_libraries(appVelixHost PRIVATE dwmapi ole32 mfplat mfreadwrite mfuuid uuid)
    endif()
endif()

# 编出来的程序叫 Velix(macOS 上是 Velix.app，Windows 上是 Velix.exe)；CMake 里的目标名还叫 appVelixHost，IDE 里的运行配置不用改
set_target_properties(appVelixHost PROPERTIES
    OUTPUT_NAME Velix
    MACOSX_BUNDLE_BUNDLE_NAME Velix
    MACOSX_BUNDLE_GUI_IDENTIFIER com.chiaple.velix
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

target_link_libraries(appVelixHost
    PRIVATE velixcore Qt6::Widgets Qt6::Svg
    Qt6::GuiPrivate  # 示波器显卡绘制用的 QRhi(Qt 的跨平台图形接口：macOS 上是 Metal)，头文件在 Gui 的半公开部分
)
if(TARGET Qt6::Concurrent)
    target_link_libraries(appVelixHost PRIVATE Qt6::Concurrent)
endif()
if(TARGET Qt6::WebSockets)
    target_sources(appVelixHost PRIVATE src/ui/connection/websocketpanel.h src/ui/connection/websocketpanel.cpp)
endif()
if(TARGET Qt6::SerialBus)
    target_sources(appVelixHost PRIVATE src/ui/connection/canbuspanel.h src/ui/connection/canbuspanel.cpp)
endif()
if(TARGET ssh)
    target_sources(appVelixHost PRIVATE src/ui/connection/sshpanel.h src/ui/connection/sshpanel.cpp)
endif()
qt_add_resources(appVelixHost "updater"
    PREFIX "/updater"
    BASE assets/updater
    FILES assets/updater/install-macos.sh assets/updater/install-windows.ps1)
# 程序的版本号(「检查更新」拿它跟最新版本比)。打包发布时用标签的版本(-DVELIX_RELEASE_VERSION=0.3.0)，
# 平时用上面 project() 里写的
if(VELIX_RELEASE_VERSION)
    set(VELIX_VERSION ${VELIX_RELEASE_VERSION})
else()
    set(VELIX_VERSION ${PROJECT_VERSION})
endif()
if(UNIX AND NOT EMSCRIPTEN)
    find_package(Iconv REQUIRED)
    target_link_libraries(appVelixHost PRIVATE Iconv::Iconv)
endif()
target_compile_definitions(appVelixHost PRIVATE VELIX_VERSION="${VELIX_VERSION}")

if(TARGET Qt6::Multimedia)
    target_link_libraries(appVelixHost PRIVATE Qt6::Multimedia)
    if(WIN32)
        target_link_libraries(appVelixHost PRIVATE ole32)
    endif()
    target_compile_definitions(appVelixHost PRIVATE VELIX_HAS_MULTIMEDIA)
endif()

if(EMSCRIPTEN)
    # 设置、编辑流程这些对话框用 exec() 打开：代码停在那里等用户点确定。
    # 浏览器默认不许这样"停下来等"，ASYNCIFY 让编译器把代码改写成能暂停、再接着跑的样子(网页会大一些)。
    # Emscripten 默认 STACK_SIZE 仅 64KB、ASYNCIFY_STACK_SIZE 仅 4KB，Qt Widgets 深调用栈会在 doRewind 时溢出。
    set_property(TARGET appVelixHost PROPERTY QT_WASM_INITIAL_MEMORY 128MB)
    target_link_options(appVelixHost PRIVATE
        -sASYNCIFY
        -sSTACK_SIZE=5MB
        -sASYNCIFY_STACK_SIZE=524288
        "SHELL:--js-library ${CMAKE_CURRENT_SOURCE_DIR}/src/wasm/sync_fsync.js"
        -Os
    )
endif()

include(GNUInstallDirs)
install(TARGETS appVelixHost
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# ---------- 单元测试 ----------
# 构建后在构建目录里运行 ctest，或者直接运行 tst_streamdecoder / tst_automation
# 网页版不编测试：测试在桌面上跑就够了
if(EMSCRIPTEN)
    return()
endif()

enable_testing()

if(APPLE OR WIN32)
    add_executable(tst_audiopipeline tests/tst_audiopipeline.cpp)
    target_include_directories(tst_audiopipeline PRIVATE src)
    if(APPLE)
        target_link_libraries(tst_audiopipeline PRIVATE Qt6::Core "-framework AudioToolbox" "-framework CoreFoundation")
    else()
        target_link_libraries(tst_audiopipeline PRIVATE Qt6::Core ole32 mfplat mfreadwrite mfuuid uuid)
        set_target_properties(tst_audiopipeline PROPERTIES WIN32_EXECUTABLE FALSE)
    endif()
    add_test(NAME tst_audiopipeline COMMAND tst_audiopipeline)
endif()

qt_add_executable(tst_streamdecoder tests/tst_streamdecoder.cpp)
target_link_libraries(tst_streamdecoder PRIVATE velixcore Qt6::Test)
add_test(NAME tst_streamdecoder COMMAND tst_streamdecoder)

qt_add_executable(tst_protocol tests/tst_protocol.cpp)
target_link_libraries(tst_protocol PRIVATE velixcore Qt6::Test)
add_test(NAME tst_protocol COMMAND tst_protocol)

qt_add_executable(tst_automation tests/tst_automation.cpp)
target_link_libraries(tst_automation PRIVATE velixcore Qt6::Test)
# 测试要读 docs 里的格式说明，核对里面的完整例子都能读进来
target_compile_definitions(tst_automation PRIVATE VELIX_DOCS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs")
add_test(NAME tst_automation COMMAND tst_automation)

qt_add_executable(tst_filetransfer tests/tst_filetransfer.cpp)
target_link_libraries(tst_filetransfer PRIVATE velixcore Qt6::Test)
add_test(NAME tst_filetransfer COMMAND tst_filetransfer)
# 假的外部烧录工具：测调用命令行工具烧录(参数、进度、退出码)
add_executable(fakeprogrammer tests/fakeprogrammer.cpp)
target_compile_definitions(fakeprogrammer PRIVATE _CRT_SECURE_NO_WARNINGS)  # MSVC：fopen / getenv 不报「不安全」
add_dependencies(tst_filetransfer fakeprogrammer)
target_compile_definitions(tst_filetransfer PRIVATE FAKE_PROGRAMMER="$<TARGET_FILE:fakeprogrammer>")

qt_add_executable(tst_serialoptions tests/tst_serialoptions.cpp)
target_link_libraries(tst_serialoptions PRIVATE velixcore Qt6::Test)
add_test(NAME tst_serialoptions COMMAND tst_serialoptions)

qt_add_executable(tst_configbundle tests/tst_configbundle.cpp)
target_link_libraries(tst_configbundle PRIVATE velixcore Qt6::Test)
add_test(NAME tst_configbundle COMMAND tst_configbundle)

# 插件例子(examples/plugins/led)：测试里加载它，看插件接口、加载、存取设置都通。不打包进安装包
include(sdk/cmake/VelixPlugin.cmake)
add_library(velix_example_led MODULE examples/plugins/led/ledplugin.cpp)
target_include_directories(velix_example_led PRIVATE sdk/include)
target_link_libraries(velix_example_led PRIVATE Qt6::Widgets)
set_target_properties(velix_example_led PROPERTIES AUTOMOC ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins)
# 顺便用 SDK 的打包函数生成安装包，测试里拿它安装
velix_package_plugin(velix_example_led MANIFEST examples/plugins/led/manifest.json
                     OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-packages)
# 协议插件、信号处理插件的例子：只用 QtCore
foreach(example protocol processor)
    add_library(velix_example_${example} MODULE examples/plugins/${example}/${example}plugin.cpp)
    target_include_directories(velix_example_${example} PRIVATE sdk/include)
    target_link_libraries(velix_example_${example} PRIVATE Qt6::Core)
    set_target_properties(velix_example_${example} PROPERTIES AUTOMOC ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins
                          RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins)
endforeach()
# 插件模板(sdk/template)：照用户的用法用它自己的 CMakeLists 编，保证模板一直能编、能加载
add_subdirectory(sdk/template)
set_target_properties(my_velix_plugin PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins-template
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins-template)
# 插件崩溃检测的测试插件：单独放一个文件夹，别的测试加载 test-plugins 时不会带上它
add_library(velix_test_crash MODULE tests/plugins/crashplugin.cpp)
target_include_directories(velix_test_crash PRIVATE sdk/include)
target_link_libraries(velix_test_crash PRIVATE Qt6::Widgets)
set_target_properties(velix_test_crash PROPERTIES AUTOMOC ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins-crash
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins-crash)
qt_add_executable(tst_plugins tests/tst_plugins.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/nativeclip.cpp src/ui/nativeclip.h
    src/ui/plugintile.cpp src/ui/plugintile.h
    src/ui/channellistmodel.cpp src/ui/channellistmodel.h
    src/ui/unsupportedtile.cpp src/ui/unsupportedtile.h
    src/ui/settingsformdialog.cpp src/ui/settingsformdialog.h
    src/ui/pluginmanager.cpp src/ui/pluginmanager.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_include_directories(tst_plugins PRIVATE sdk/include)
target_link_libraries(tst_plugins PRIVATE velixcore Qt6::Widgets Qt6::Test)
target_compile_definitions(tst_plugins PRIVATE VELIX_TEST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/test-plugins"
                                               VELIX_TEST_CRASH_PLUGIN_DIR="${CMAKE_BINARY_DIR}/test-plugins-crash"
                                               VELIX_TEST_TEMPLATE_PLUGIN_DIR="${CMAKE_BINARY_DIR}/test-plugins-template"
                                               VELIX_TEST_PACKAGE_DIR="${CMAKE_BINARY_DIR}/test-packages"
                                               VELIX_CMAKE_COMMAND="${CMAKE_COMMAND}"
                                               VELIX_PACK_SCRIPT="${CMAKE_SOURCE_DIR}/sdk/cmake/pack_vxplugin.cmake")
add_dependencies(tst_plugins velix_example_led velix_example_protocol velix_example_processor velix_test_crash my_velix_plugin)
add_test(NAME tst_plugins COMMAND tst_plugins)

qt_add_executable(tst_can tests/tst_can.cpp)
target_link_libraries(tst_can PRIVATE velixcore Qt6::Test)
add_test(NAME tst_can COMMAND tst_can)

qt_add_executable(tst_network tests/tst_network.cpp)
target_link_libraries(tst_network PRIVATE velixcore Qt6::Test)
add_test(NAME tst_network COMMAND tst_network)

qt_add_executable(tst_recording tests/tst_recording.cpp)
target_link_libraries(tst_recording PRIVATE velixcore Qt6::Test)
add_test(NAME tst_recording COMMAND tst_recording)

qt_add_executable(tst_recordingui tests/tst_recordingui.cpp
    src/ui/connection/replaypanel.cpp src/ui/connection/replaypanel.h
    src/ui/connection/connectionpanel.h src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_recordingui PRIVATE velixcore Qt6::Widgets Qt6::Test)
qt_add_resources(tst_recordingui "recording_ui_colors" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss)
add_test(NAME tst_recordingui COMMAND tst_recordingui)

qt_add_executable(tst_mqtt tests/tst_mqtt.cpp)
target_link_libraries(tst_mqtt PRIVATE velixcore Qt6::Test)
add_test(NAME tst_mqtt COMMAND tst_mqtt)

qt_add_executable(tst_terminal tests/tst_terminal.cpp)
target_link_libraries(tst_terminal PRIVATE velixcore Qt6::Test)
add_test(NAME tst_terminal COMMAND tst_terminal)

qt_add_executable(tst_axissmoother tests/tst_axissmoother.cpp)
target_link_libraries(tst_axissmoother PRIVATE velixcore Qt6::Test)
add_test(NAME tst_axissmoother COMMAND tst_axissmoother)
qt_add_executable(tst_binning tests/tst_binning.cpp)
target_link_libraries(tst_binning PRIVATE velixcore Qt6::Test)
add_test(NAME tst_binning COMMAND tst_binning)

qt_add_executable(tst_plotexport tests/tst_plotexport.cpp src/ui/plotexport.cpp src/ui/plotexport.h)
target_link_libraries(tst_plotexport PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Svg Qt6::Concurrent)
add_test(NAME tst_plotexport COMMAND tst_plotexport)

qt_add_executable(tst_computation tests/tst_computation.cpp src/ui/latestcomputation.h)
target_link_libraries(tst_computation PRIVATE velixcore Qt6::Test Qt6::Concurrent)
add_test(NAME tst_computation COMMAND tst_computation)
qt_add_executable(tst_arraygrid tests/tst_arraygrid.cpp)
target_link_libraries(tst_arraygrid PRIVATE velixcore Qt6::Test)
add_test(NAME tst_arraygrid COMMAND tst_arraygrid)
qt_add_executable(tst_imageframe tests/tst_imageframe.cpp)
target_link_libraries(tst_imageframe PRIVATE velixcore Qt6::Test)
add_test(NAME tst_imageframe COMMAND tst_imageframe)

qt_add_executable(tst_attitude tests/tst_attitude.cpp)
target_link_libraries(tst_attitude PRIVATE velixcore Qt6::Test)
add_test(NAME tst_attitude COMMAND tst_attitude)

qt_add_executable(tst_modelmesh tests/tst_modelmesh.cpp)
target_link_libraries(tst_modelmesh PRIVATE velixcore Qt6::Test)
add_test(NAME tst_modelmesh COMMAND tst_modelmesh)

qt_add_executable(tst_virtualgrapheditor tests/tst_virtualgrapheditor.cpp
    src/ui/smoothing.cpp src/ui/smoothing.h
    src/ui/glowfader.cpp src/ui/glowfader.h
    src/ui/standardbuttontext.cpp src/ui/standardbuttontext.h
    src/ui/channelpanel.cpp src/ui/channelpanel.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/channelprofilesdialog.cpp src/ui/channelprofilesdialog.h
    src/ui/customprotocoldialog.cpp src/ui/customprotocoldialog.h
    src/ui/customprotocoldialog_ui.cpp src/ui/customprotocoldialog_parsetest.cpp src/ui/customprotocoldialog_parts.h
    src/ui/functiondialog.cpp src/ui/functiondialog.h
    src/ui/codeeditor.cpp src/ui/codeeditor.h
    src/ui/virtualchannelgrapheditor.cpp
    src/ui/virtualchannelgrapheditor.h
    src/ui/channellistmodel.cpp
    src/ui/channellistmodel.h
    src/ui/theme.cpp
    src/ui/theme.h
    src/ui/displayframeclock.cpp src/ui/displayframeclock.h
    src/ui/columnraster.cpp src/ui/columnraster.h
    src/ui/waveformview.cpp
    src/ui/waveformgpulayer.cpp src/ui/waveformgpulayer.h
    src/ui/waveformview_overlays.cpp src/ui/waveformview_p.h
    src/ui/waveformview.h
    src/ui/shortcuts.cpp
    src/ui/shortcuts.h
    src/ui/shortcutdialog.cpp
    src/ui/shortcutdialog.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_virtualgrapheditor PRIVATE velixcore Qt6::Widgets Qt6::GuiPrivate Qt6::Test Qt6::Concurrent)
add_test(NAME tst_virtualgrapheditor COMMAND tst_virtualgrapheditor)

qt_add_executable(tst_layoutlock tests/tst_layoutlock.cpp
    src/ui/pageclosecommand.cpp src/ui/pageclosecommand.h
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/tilecanvas.cpp src/ui/tilecanvas.h
    src/ui/buttontile.cpp src/ui/buttontile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_layoutlock PRIVATE velixcore Qt6::Widgets Qt6::Test)
if(WIN32)
    # 独立窗口在 Windows 上用系统圆角(见 tilecanvas.cpp)
    target_sources(tst_layoutlock PRIVATE src/ui/winwindow.h src/ui/winwindow.cpp)
    target_link_libraries(tst_layoutlock PRIVATE dwmapi)
elseif(APPLE)
    # 独立窗口拖边缘缩放时由系统锁定长宽比(见 tilecanvas.cpp)
    target_sources(tst_layoutlock PRIVATE src/ui/macwindow.h src/ui/macwindow.mm)
    target_link_libraries(tst_layoutlock PRIVATE "-framework AppKit")
endif()
add_test(NAME tst_layoutlock COMMAND tst_layoutlock)
qt_add_executable(tst_buttontile tests/tst_buttontile.cpp
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/buttontile.cpp src/ui/buttontile.h
    src/ui/switchtile.cpp src/ui/switchtile.h
    src/ui/switchview.cpp src/ui/switchview.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_buttontile PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_buttontile COMMAND tst_buttontile)
qt_add_executable(tst_revealhover tests/tst_revealhover.cpp
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/theme.cpp src/ui/theme.h
)
target_link_libraries(tst_revealhover PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_revealhover COMMAND tst_revealhover)
qt_add_executable(tst_selecttile tests/tst_selecttile.cpp
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/selecttile.cpp src/ui/selecttile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_selecttile PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_selecttile COMMAND tst_selecttile)
qt_add_executable(tst_knobtile tests/tst_knobtile.cpp
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/slidertile.cpp src/ui/slidertile.h
    src/ui/knobtile.cpp src/ui/knobtile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_knobtile PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_knobtile COMMAND tst_knobtile)
qt_add_executable(tst_rotor tests/tst_rotor.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/rotortile.cpp src/ui/rotortile.h
    src/ui/model3dgpurenderer.cpp src/ui/model3dgpurenderer.h
    src/ui/statictile.cpp src/ui/statictile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_rotor PRIVATE velixcore Qt6::Widgets Qt6::GuiPrivate Qt6::Test)
qt_add_resources(tst_rotor "rotor_test_colors" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss)
qt_add_resources(tst_rotor "rotor_test_shaders" PREFIX "/" BASE assets FILES
    assets/shaders/model3d.vert.qsb
    assets/shaders/model3d.frag.qsb)
add_test(NAME tst_rotor COMMAND tst_rotor)
qt_add_executable(tst_frameinspector tests/tst_frameinspector.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/frameinspectortile.cpp src/ui/frameinspectortile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_frameinspector PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_frameinspector COMMAND tst_frameinspector)
qt_add_executable(tst_waterfall tests/tst_waterfall.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/waterfalltile.cpp src/ui/waterfalltile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_waterfall PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Concurrent)
add_test(NAME tst_waterfall COMMAND tst_waterfall)
qt_add_executable(tst_joystick tests/tst_joystick.cpp
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/joysticktile.cpp src/ui/joysticktile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_joystick PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_joystick COMMAND tst_joystick)
qt_add_executable(tst_theme tests/tst_theme.cpp
    src/ui/timelinebar.cpp src/ui/timelinebar.h
    src/ui/timelineslider.cpp src/ui/timelineslider.h
    src/ui/smoothing.cpp src/ui/smoothing.h
    src/ui/ambientrenderer.cpp src/ui/ambientrenderer.h
    src/ui/tilecatalogdialog.cpp src/ui/tilecatalogdialog.h
    src/ui/tileusage.cpp src/ui/tileusage.h
    src/ui/appearancedialog.cpp src/ui/appearancedialog.h
    src/ui/imagecropdialog.cpp src/ui/imagecropdialog.h
    src/ui/helptext.cpp src/ui/helptext.h
    src/ui/theme.cpp src/ui/theme.h
)
qt_add_resources(tst_theme "theme_settings_test" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss src/style/close.svg)
target_link_libraries(tst_theme PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Concurrent Qt6::Svg)
add_test(NAME tst_theme COMMAND tst_theme)
qt_add_executable(tst_templates tests/tst_templates.cpp)
target_link_libraries(tst_templates PRIVATE velixcore Qt6::Test)
target_compile_definitions(tst_templates PRIVATE VELIX_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME tst_templates COMMAND tst_templates)
qt_add_executable(tst_parametertile tests/tst_parametertile.cpp
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/parametertile.cpp src/ui/parametertile.h
    src/ui/glass.cpp src/ui/glass.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_parametertile PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_parametertile COMMAND tst_parametertile)
qt_add_executable(tst_reference tests/tst_reference.cpp
    src/ui/connection/connectionpanel.h
    src/ui/connection/simulatedpanel.cpp src/ui/connection/simulatedpanel.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/waveformtile.cpp src/ui/waveformtile.h
    src/ui/plotexport.cpp src/ui/plotexport.h
    src/ui/harmonicpanel.cpp src/ui/harmonicpanel.h
    src/ui/displayframeclock.cpp src/ui/displayframeclock.h
    src/ui/columnraster.cpp src/ui/columnraster.h
    src/ui/waveformview.cpp src/ui/waveformview.h
    src/ui/waveformgpulayer.cpp src/ui/waveformgpulayer.h
    src/ui/waveformview_overlays.cpp src/ui/waveformview_p.h
    src/ui/spectrumview.cpp src/ui/spectrumview.h
    src/ui/triggerdialog.cpp src/ui/triggerdialog.h
    src/ui/smoothing.cpp src/ui/smoothing.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
qt_add_resources(tst_reference "harmonic_test_colors" PREFIX "/" BASE src FILES src/style/colors.json)
target_link_libraries(tst_reference PRIVATE velixcore Qt6::Widgets Qt6::GuiPrivate Qt6::Test Qt6::Concurrent Qt6::Svg)
add_test(NAME tst_reference COMMAND tst_reference)
qt_add_executable(tst_numbertile tests/tst_numbertile.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/numbertile.cpp src/ui/numbertile.h
    src/ui/variablecompleter.cpp src/ui/variablecompleter.h
    src/ui/flowstatustile.cpp src/ui/flowstatustile.h
    src/ui/elidedlabel.cpp src/ui/elidedlabel.h
    src/ui/indicatortile.cpp src/ui/indicatortile.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_numbertile PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_numbertile COMMAND tst_numbertile)

qt_add_executable(tst_commandpanel tests/tst_commandpanel.cpp
    src/ui/commandpanel.cpp src/ui/commandpanel.h
    src/ui/modbuscommandeditor.cpp src/ui/modbuscommandeditor.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/elidedlabel.cpp src/ui/elidedlabel.h
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_commandpanel PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_commandpanel COMMAND tst_commandpanel)

# 文件区的「在线位置」窗口
qt_add_executable(tst_remoteui tests/tst_remoteui.cpp
    src/ui/remotebrowserdialog.cpp src/ui/remotebrowserdialog.h
    src/ui/theme.cpp src/ui/theme.h
)
qt_add_resources(tst_remoteui "remote_ui_style" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss
    src/style/cloud.svg src/style/file.svg src/style/files.svg src/style/plus.svg src/style/reset.svg src/style/arrow-up.svg)
target_link_libraries(tst_remoteui PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Svg)
add_test(NAME tst_remoteui COMMAND tst_remoteui)

# 自动化相关对话框(流程、步骤、触发规则、运行前询问变量)：只编对话框自己用到的界面文件
qt_add_executable(tst_automationui tests/tst_automationui.cpp
    src/ui/flowdialog.cpp src/ui/flowdialog.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/codeeditor.cpp src/ui/codeeditor.h
    src/ui/stepdialog.cpp src/ui/stepdialog.h
    src/ui/modbuscommandeditor.cpp src/ui/modbuscommandeditor.h
    src/ui/filescopeeditor.cpp src/ui/filescopeeditor.h
    src/ui/ruledialog.cpp src/ui/ruledialog.h
    src/ui/variableprompt.cpp src/ui/variableprompt.h
    src/ui/folderchooser.cpp src/ui/folderchooser.h
    src/ui/flowcodehighlighter.cpp src/ui/flowcodehighlighter.h
    src/ui/matcheditor.cpp src/ui/matcheditor.h
    src/ui/checkgroupeditor.cpp src/ui/checkgroupeditor.h
    src/ui/checksumsettingseditor.cpp src/ui/checksumsettingseditor.h
    src/ui/transferoptionseditor.cpp src/ui/transferoptionseditor.h
    src/ui/variablebutton.cpp src/ui/variablebutton.h
    src/ui/soundplayer.cpp src/ui/soundplayer.h
    src/ui/loglevel.cpp src/ui/loglevel.h
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/elidedlabel.cpp src/ui/elidedlabel.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
)
target_link_libraries(tst_automationui PRIVATE velixcore Qt6::Widgets Qt6::Test)
if(TARGET Qt6::Multimedia)
    target_link_libraries(tst_automationui PRIVATE Qt6::Multimedia)
    target_compile_definitions(tst_automationui PRIVATE VELIX_HAS_MULTIMEDIA)
endif()
add_test(NAME tst_automationui COMMAND tst_automationui)

qt_add_executable(tst_commands tests/tst_commands.cpp)
target_link_libraries(tst_commands PRIVATE velixcore Qt6::Test)
add_test(NAME tst_commands COMMAND tst_commands)

qt_add_executable(tst_threephase tests/tst_threephase.cpp)
target_link_libraries(tst_threephase PRIVATE velixcore Qt6::Test)
add_test(NAME tst_threephase COMMAND tst_threephase)

qt_add_executable(tst_trigger tests/tst_trigger.cpp)
target_link_libraries(tst_trigger PRIVATE velixcore Qt6::Test)
add_test(NAME tst_trigger COMMAND tst_trigger)

qt_add_executable(tst_frametime tests/tst_frametime.cpp)
target_link_libraries(tst_frametime PRIVATE velixcore Qt6::Test)
add_test(NAME tst_frametime COMMAND tst_frametime)

qt_add_executable(tst_logging tests/tst_logging.cpp)
target_link_libraries(tst_logging PRIVATE velixcore Qt6::Test)
add_test(NAME tst_logging COMMAND tst_logging)

qt_add_executable(tst_functiongraph tests/tst_functiongraph.cpp)
target_link_libraries(tst_functiongraph PRIVATE velixcore Qt6::Test)
add_test(NAME tst_functiongraph COMMAND tst_functiongraph)

qt_add_executable(tst_functionasync tests/tst_functionasync.cpp)
target_link_libraries(tst_functionasync PRIVATE velixcore Qt6::Test)
add_test(NAME tst_functionasync COMMAND tst_functionasync)

qt_add_executable(tst_performance tests/tst_performance.cpp)
target_link_libraries(tst_performance PRIVATE velixcore Qt6::Test)
add_test(NAME tst_performance COMMAND tst_performance)

qt_add_executable(tst_language tests/tst_language.cpp)
target_link_libraries(tst_language PRIVATE velixcore Qt6::Test)
target_compile_definitions(tst_language PRIVATE VELIX_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME tst_language COMMAND tst_language)

qt_add_executable(tst_stallwatch tests/tst_stallwatch.cpp
    src/ui/stallwatchapplication.cpp src/ui/stallwatchapplication.h
)
target_link_libraries(tst_stallwatch PRIVATE velixcore Qt6::Widgets Qt6::Test)
add_test(NAME tst_stallwatch COMMAND tst_stallwatch)

# 校验计算器窗口(#12)
qt_add_executable(tst_checksumwindow tests/tst_checksumwindow.cpp
    src/ui/checksumwindow.cpp src/ui/checksumwindow.h
    src/ui/checksumsettingseditor.cpp src/ui/checksumsettingseditor.h
    src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_checksumwindow PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Svg)
qt_add_resources(tst_checksumwindow "test_checksum_colors" PREFIX "/" BASE src FILES src/style/colors.json)
add_test(NAME tst_checksumwindow COMMAND tst_checksumwindow)

# 参数化 CRC 引擎(#12)
qt_add_executable(tst_checksum tests/tst_checksum.cpp)
target_link_libraries(tst_checksum PRIVATE velixcore Qt6::Test)
add_test(NAME tst_checksum COMMAND tst_checksum)

qt_add_executable(tst_modbus tests/tst_modbus.cpp)
target_link_libraries(tst_modbus PRIVATE velixcore Qt6::Test)
add_test(NAME tst_modbus COMMAND tst_modbus)

qt_add_executable(tst_rtt tests/tst_rtt.cpp)
target_link_libraries(tst_rtt PRIVATE velixcore Qt6::Test)
add_test(NAME tst_rtt COMMAND tst_rtt)

qt_add_executable(tst_csvexport tests/tst_csvexport.cpp)
target_link_libraries(tst_csvexport PRIVATE velixcore Qt6::Test)
add_test(NAME tst_csvexport COMMAND tst_csvexport)

qt_add_executable(tst_channelsender tests/tst_channelsender.cpp)
target_link_libraries(tst_channelsender PRIVATE velixcore Qt6::Test)
add_test(NAME tst_channelsender COMMAND tst_channelsender)


    qt_add_executable(tst_imagetile tests/tst_imagetile.cpp
        src/ui/imagetile.cpp src/ui/imagetile.h
        src/ui/contourtile.cpp src/ui/contourtile.h
        src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
        src/ui/theme.cpp src/ui/theme.h)
    target_link_libraries(tst_imagetile PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Concurrent)
    qt_add_resources(tst_imagetile "test_image_colors" PREFIX "/" BASE src FILES src/style/colors.json)
    add_test(NAME tst_imagetile COMMAND tst_imagetile)

    qt_add_executable(tst_videotile tests/tst_videotile.cpp
        src/ui/videotile.cpp src/ui/videotile.h
        src/ui/videosubtitles.cpp src/ui/videosubtitles.h
        src/ui/glass.cpp src/ui/glass.h
        src/ui/localmediaserver.cpp src/ui/localmediaserver.h
        src/ui/tile.cpp src/ui/tile.h
        src/ui/revealhover.cpp src/ui/revealhover.h
        src/ui/theme.cpp src/ui/theme.h)
    target_link_libraries(tst_videotile PRIVATE velixcore Qt6::Widgets Qt6::Test)
    if(TARGET Iconv::Iconv)
        target_link_libraries(tst_videotile PRIVATE Iconv::Iconv)
    endif()
    if(TARGET Qt6::Multimedia)
        target_link_libraries(tst_videotile PRIVATE Qt6::Multimedia)
        if(WIN32)
            target_link_libraries(tst_videotile PRIVATE ole32)
        endif()
        target_compile_definitions(tst_videotile PRIVATE VELIX_HAS_MULTIMEDIA)
    endif()
    qt_add_resources(tst_videotile "test_video_colors" PREFIX "/" BASE src FILES
        src/style/colors.json src/style/close.svg src/style/star.svg src/style/star-filled.svg ${VELIX_VIDEO_ICONS})
    add_test(NAME tst_videotile COMMAND tst_videotile)

    # 文件管理器控件：方格 / 列表、文件夹、搜索、收藏、缩略图(图片和视频)
    qt_add_executable(tst_filebrowser tests/tst_filebrowser.cpp
        src/ui/filebrowsertile.cpp src/ui/filebrowsertile.h
        src/ui/filebrowserdelegate.cpp src/ui/filebrowserdelegate.h
        src/ui/breadcrumb.cpp src/ui/breadcrumb.h
        src/ui/thumbnailcache.cpp src/ui/thumbnailcache.h
        src/ui/localmediaserver.cpp src/ui/localmediaserver.h
        src/ui/elidedlabel.cpp src/ui/elidedlabel.h
        src/ui/tile.cpp src/ui/tile.h
        src/ui/revealhover.cpp src/ui/revealhover.h
        src/ui/theme.cpp src/ui/theme.h)
    target_link_libraries(tst_filebrowser PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Svg)
    if(TARGET Qt6::Multimedia)
        target_link_libraries(tst_filebrowser PRIVATE Qt6::Multimedia)
        if(WIN32)
            target_link_libraries(tst_filebrowser PRIVATE ole32)
        endif()
        target_compile_definitions(tst_filebrowser PRIVATE VELIX_HAS_MULTIMEDIA)
    endif()
    qt_add_resources(tst_filebrowser "test_filebrowser_style" PREFIX "/" BASE src FILES src/style/colors.json
        src/style/star.svg src/style/star-filled.svg src/style/folder.svg src/style/file.svg
        src/style/cloud.svg src/style/link.svg src/style/check.svg src/style/arrow-up.svg
        src/style/view-grid.svg src/style/view-list.svg src/style/video-play.svg)
    add_test(NAME tst_filebrowser COMMAND tst_filebrowser)

    qt_add_executable(tst_filepanel tests/tst_filepanel.cpp
        src/ui/filepanel.cpp src/ui/filepanel_linked.cpp src/ui/filepanel_source.cpp src/ui/filepanel.h
        src/ui/filebrowserdelegate.cpp src/ui/filebrowserdelegate.h
        src/ui/breadcrumb.cpp src/ui/breadcrumb.h
        src/ui/thumbnailcache.cpp src/ui/thumbnailcache.h
        src/ui/elidedlabel.cpp src/ui/elidedlabel.h
        src/ui/revealhover.cpp src/ui/revealhover.h
        src/ui/localmediaserver.cpp src/ui/localmediaserver.h
        src/ui/remotebrowserdialog.cpp src/ui/remotebrowserdialog.h
        src/ui/transferoptionseditor.cpp src/ui/transferoptionseditor.h
        src/ui/helptext.cpp src/ui/helptext.h
        src/ui/theme.cpp src/ui/theme.h)
    target_link_libraries(tst_filepanel PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Svg)
    if(TARGET Qt6::Multimedia)
        target_link_libraries(tst_filepanel PRIVATE Qt6::Multimedia)
        if(WIN32)
            target_link_libraries(tst_filepanel PRIVATE ole32)
        endif()
        target_compile_definitions(tst_filepanel PRIVATE VELIX_HAS_MULTIMEDIA)
    endif()
    qt_add_resources(tst_filepanel "test_filepanel_style" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss
        src/style/check.svg src/style/close.svg src/style/cloud.svg src/style/link.svg src/style/more.svg src/style/plus.svg
        src/style/settings.svg src/style/star.svg src/style/star-filled.svg src/style/arrow-up.svg
        src/style/folder.svg src/style/file.svg src/style/video-play.svg src/style/view-grid.svg src/style/view-list.svg)
    if(APPLE)
        target_sources(tst_filepanel PRIVATE src/ui/macwindow.h src/ui/macwindow.mm)
        target_link_libraries(tst_filepanel PRIVATE "-framework AppKit")
    endif()
    add_test(NAME tst_filepanel COMMAND tst_filepanel)

qt_add_executable(tst_serialassistant tests/tst_serialassistant.cpp
    src/ui/connection/modbuspanel.cpp src/ui/connection/modbuspanel.h
    src/ui/connection/modbusregisters.cpp
    src/ui/connection/connectionpanel.h
    src/ui/connection/networkpanels.cpp src/ui/connection/networkpanels.h
    src/ui/connection/serialpanel.cpp src/ui/connection/serialpanel.h
    src/ui/serialassistanttile.cpp src/ui/serialassistanttile.h
    src/ui/consoletile.cpp src/ui/consoletile.h
    src/ui/sendmenus.cpp src/ui/sendmenus.h
    src/ui/consolepanel.cpp src/ui/consolepanel.h
    src/ui/terminalview.cpp src/ui/terminalview.h
    src/ui/loglevel.cpp src/ui/loglevel.h
    src/ui/lineending.cpp src/ui/lineending.h
    src/ui/helptext.cpp src/ui/helptext.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_serialassistant PRIVATE velixcore Qt6::Widgets Qt6::Test)
qt_add_resources(tst_serialassistant "test_serial_colors" PREFIX "/" BASE src FILES src/style/colors.json)
add_test(NAME tst_serialassistant COMMAND tst_serialassistant)

qt_add_executable(tst_harmonicdecomposition tests/tst_harmonicdecomposition.cpp)
target_link_libraries(tst_harmonicdecomposition PRIVATE velixcore Qt6::Test)
add_test(NAME tst_harmonicdecomposition COMMAND tst_harmonicdecomposition)

qt_add_executable(tst_measuredresponse tests/tst_measuredresponse.cpp)
target_link_libraries(tst_measuredresponse PRIVATE velixcore Qt6::Test)
add_test(NAME tst_measuredresponse COMMAND tst_measuredresponse)

qt_add_executable(tst_bode tests/tst_bode.cpp
    src/ui/bodetile.cpp src/ui/bodetile.h
    src/ui/plotexport.cpp src/ui/plotexport.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/helptext.cpp src/ui/helptext.h
    src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_bode PRIVATE velixcore Qt6::Widgets Qt6::Test Qt6::Concurrent Qt6::Svg)
qt_add_resources(tst_bode "bode_test_colors" PREFIX "/" BASE src FILES src/style/colors.json)
add_test(NAME tst_bode COMMAND tst_bode)

qt_add_executable(tst_ai tests/tst_ai.cpp src/ui/agentpanel.cpp src/ui/agentcodeblock.cpp src/ui/agentcodeblock.h src/ui/agentpanel.h
    src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_ai PRIVATE velixcore Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME tst_ai COMMAND tst_ai)

qt_add_executable(tst_mcp tests/tst_mcp.cpp)
target_link_libraries(tst_mcp PRIVATE velixcore Qt6::Network Qt6::Test)
add_test(NAME tst_mcp COMMAND tst_mcp)

qt_add_executable(tst_remotevelixpanel tests/tst_remotevelixpanel.cpp
    src/ui/connection/remotevelixpanel.cpp src/ui/connection/remotevelixpanel.h
    src/ui/connection/connectionpanel.h
    src/ui/theme.cpp src/ui/theme.h
)
target_link_libraries(tst_remotevelixpanel PRIVATE velixcore Qt6::Widgets Qt6::Network Qt6::Test)
add_test(NAME tst_remotevelixpanel COMMAND tst_remotevelixpanel)

qt_add_executable(tst_cloudfs tests/tst_cloudfs.cpp)
target_link_libraries(tst_cloudfs PRIVATE velixcore Qt6::Test)
add_test(NAME tst_cloudfs COMMAND tst_cloudfs)

qt_add_executable(tst_mediastream tests/tst_mediastream.cpp src/ui/localmediaserver.cpp src/ui/localmediaserver.h)
target_include_directories(tst_mediastream PRIVATE src)
target_link_libraries(tst_mediastream PRIVATE velixcore Qt6::Test)
add_test(NAME tst_mediastream COMMAND tst_mediastream)

qt_add_executable(tst_remotefs tests/tst_remotefs.cpp)
target_link_libraries(tst_remotefs PRIVATE velixcore Qt6::Test)
add_test(NAME tst_remotefs COMMAND tst_remotefs)

qt_add_executable(tst_commandregistry tests/tst_commandregistry.cpp)
target_link_libraries(tst_commandregistry PRIVATE velixcore Qt6::Test)
add_test(NAME tst_commandregistry COMMAND tst_commandregistry)

qt_add_executable(tst_commandpalette tests/tst_commandpalette.cpp
    src/ui/commandpalette.cpp src/ui/commandpalette.h src/ui/theme.cpp src/ui/theme.h)
target_link_libraries(tst_commandpalette PRIVATE velixcore Qt6::Widgets Qt6::Test)
qt_add_resources(tst_commandpalette "command_palette_colors" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss)
add_test(NAME tst_commandpalette COMMAND tst_commandpalette)

qt_add_executable(tst_model3d tests/tst_model3d.cpp
    src/ui/model3dgpurenderer.cpp src/ui/model3dgpurenderer.h
    src/ui/attitudetile.cpp src/ui/attitudetile.h
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h)
target_link_libraries(tst_model3d PRIVATE velixcore Qt6::Widgets Qt6::GuiPrivate Qt6::Test)
qt_add_resources(tst_model3d "test_model3d_colors" PREFIX "/" BASE src FILES src/style/colors.json)
qt_add_resources(tst_model3d "test_model3d_shaders" PREFIX "/" BASE assets FILES
    assets/shaders/model3d.vert.qsb
    assets/shaders/model3d.frag.qsb)
add_test(NAME tst_model3d COMMAND tst_model3d)

qt_add_executable(tst_renderperf tests/tst_renderperf.cpp
    src/ui/tile.cpp src/ui/tile.h
    src/ui/revealhover.cpp src/ui/revealhover.h
    src/ui/theme.cpp src/ui/theme.h
    src/ui/helptext.cpp src/ui/helptext.h
    src/ui/channelchecklist.cpp src/ui/channelchecklist.h
    src/ui/smoothing.cpp src/ui/smoothing.h
    src/ui/displayframeclock.cpp src/ui/displayframeclock.h
    src/ui/columnraster.cpp src/ui/columnraster.h
    src/ui/waveformgpulayer.cpp src/ui/waveformgpulayer.h
    src/ui/waveformview.cpp src/ui/waveformview.h
    src/ui/waveformview_overlays.cpp src/ui/waveformview_p.h
    src/ui/waterfalltile.cpp src/ui/waterfalltile.h
    src/ui/trajectorytile.cpp src/ui/trajectorytile.h
    src/ui/xytile.cpp src/ui/xytile.h
    src/ui/heatmaptile.cpp src/ui/heatmaptile.h
    src/ui/particletile.cpp src/ui/particletile.h)
target_link_libraries(tst_renderperf PRIVATE velixcore Qt6::Widgets Qt6::GuiPrivate Qt6::Test Qt6::Concurrent)
qt_add_resources(tst_renderperf "test_renderperf_colors" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss)
qt_add_resources(tst_renderperf "test_renderperf_shaders" PREFIX "/" BASE assets FILES
    assets/shaders/waveformquad.vert.qsb
    assets/shaders/waveformquad.frag.qsb
    assets/shaders/waveformresolve.frag.qsb
    assets/shaders/waveformgrid.vert.qsb
    assets/shaders/waveformgrid.frag.qsb
    assets/shaders/waveformcurve.vert.qsb
    assets/shaders/waveformcurve.frag.qsb)
add_test(NAME tst_renderperf COMMAND tst_renderperf)

set_tests_properties(tst_streamdecoder PROPERTIES TIMEOUT 60)

# qt_add_executable 在 Windows 上默认编成「窗口程序」(没有控制台)，测试打印的结果和出错信息全丢了，
# ctest 只知道失败、不知道为什么。测试程序改成控制台程序
set_target_properties(tst_streamdecoder tst_protocol tst_automation tst_filetransfer tst_serialoptions
                      tst_configbundle tst_network tst_recording tst_recordingui tst_computation tst_plotexport tst_mqtt tst_terminal tst_axissmoother
                      tst_attitude tst_modelmesh tst_virtualgrapheditor tst_layoutlock tst_csvexport
                      tst_harmonicdecomposition tst_bode tst_measuredresponse tst_imagetile tst_buttontile tst_selecttile tst_knobtile tst_frameinspector tst_waterfall tst_joystick tst_templates tst_parametertile tst_reference tst_numbertile tst_commands tst_commandpanel tst_automationui tst_frametime tst_trigger tst_threephase tst_binning tst_arraygrid tst_imageframe tst_theme tst_logging tst_channelsender tst_checksum tst_checksumwindow tst_modbus tst_rtt
                      tst_stallwatch tst_language tst_performance tst_functionasync tst_functiongraph tst_rotor tst_can tst_plugins tst_ai tst_mcp tst_remotevelixpanel tst_commandregistry tst_commandpalette tst_revealhover tst_remotefs tst_remoteui tst_cloudfs tst_mediastream tst_videotile tst_serialassistant tst_model3d tst_renderperf
                      PROPERTIES WIN32_EXECUTABLE FALSE)

# 启动动画独立循环预览工具（仅用于界面调试，不加入 ctest）
qt_add_executable(splash_preview
    tools/splash_preview.cpp
    src/ui/splashscreen.cpp src/ui/splashscreen.h
    src/ui/theme.cpp src/ui/theme.h)
target_include_directories(splash_preview PRIVATE src)
target_compile_definitions(splash_preview PRIVATE VELIX_VERSION="${PROJECT_VERSION}")
target_link_libraries(splash_preview PRIVATE velixcore Qt6::Widgets)
qt_add_resources(splash_preview "splash_preview_style" PREFIX "/" BASE src FILES src/style/colors.json src/style/theme.qss)

cmake_minimum_required(VERSION 3.25)

# MFC 版本是独立的 Windows 工程：不依赖 Qt，可单独 configure，不影响仓库根目录的 Qt 构建。
project(PIPClientMfc VERSION 0.1.0 LANGUAGES CXX)

if (NOT WIN32)
    message(FATAL_ERROR "PIP Client 的 MFC 版本只支持 Windows 桌面。")
endif()
if (NOT MSVC)
    message(FATAL_ERROR "MFC 版本需要 MSVC 工具链（Visual Studio 2022，含“C++ MFC”组件）。")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 共享 MFC DLL：与系统/安装包的 mfc140u.dll 匹配，减小单个可执行文件体积。
set(CMAKE_MFC_FLAG 2)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ffmpeg)

# 协议定义与 Qt 版共用同一份 proto/，避免两套 wire 定义漂移。
set(PIP_PROTO_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../proto")
set(PIP_VERSION_BASE "0.4.0")
set(PIP_VERSION_PRERELEASE "mfc.1")
set(PIP_VERSION_FULL "${PIP_VERSION_BASE}-${PIP_VERSION_PRERELEASE}")

find_package(Protobuf 3.20.3 CONFIG REQUIRED)
get_target_property(PIP_PROTOC protobuf::protoc IMPORTED_LOCATION)
if (NOT PIP_PROTOC)
    get_target_property(PIP_PROTOC_CONFIGS protobuf::protoc IMPORTED_CONFIGURATIONS)
    list(GET PIP_PROTOC_CONFIGS 0 PIP_PROTOC_CONFIG)
    get_target_property(PIP_PROTOC protobuf::protoc "IMPORTED_LOCATION_${PIP_PROTOC_CONFIG}")
endif()
execute_process(
    COMMAND "${PIP_PROTOC}" --version
    RESULT_VARIABLE PIP_PROTOC_RESULT
    OUTPUT_VARIABLE PIP_PROTOC_VERSION
    ERROR_VARIABLE PIP_PROTOC_ERROR
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if (NOT PIP_PROTOC_RESULT STREQUAL "0" OR NOT PIP_PROTOC_VERSION STREQUAL "libprotoc 3.20.3")
    message(FATAL_ERROR "MFC 版本需要 libprotoc 3.20.3，当前为 '${PIP_PROTOC_VERSION}'。")
endif()

set(PIP_MFC_SOURCES
    src/main.cpp
    src/app/client_app.cpp
    src/app/client_app.h
    src/app/client_controller.cpp
    src/app/client_controller.h
    src/app/match_state.cpp
    src/app/match_state.h
    src/app/preferences.cpp
    src/app/preferences.h
    src/common/clock.cpp
    src/common/clock.h
    src/common/logger.cpp
    src/common/logger.h
    src/common/paths.cpp
    src/common/paths.h
    src/common/strings.cpp
    src/common/strings.h
    src/common/win32_error.cpp
    src/common/win32_error.h
    src/input/input_controller.cpp
    src/input/input_controller.h
    src/input/input_state.cpp
    src/input/input_state.h
    src/net/mqtt_client.cpp
    src/net/mqtt_client.h
    src/protocol/protocol_catalog.cpp
    src/protocol/protocol_catalog.h
    src/serial/serial_controller.cpp
    src/serial/serial_controller.h
    src/serial/serial_frame.cpp
    src/serial/serial_frame.h
    src/ui/arena_view.cpp
    src/ui/arena_view.h
    src/ui/client_menu.cpp
    src/ui/client_menu.h
    src/ui/draw.cpp
    src/ui/draw.h
    src/ui/hud_view.cpp
    src/ui/hud_view.h
    src/ui/main_frame.cpp
    src/ui/main_frame.h
    src/ui/theme.cpp
    src/ui/theme.h
    src/ui/ui_commands.h
    src/ui/video_view.cpp
    src/ui/video_view.h
    src/ui/welcome_view.cpp
    src/ui/welcome_view.h
    src/video/hevc_decoder.cpp
    src/video/hevc_decoder.h
    src/video/video_frame.h
    src/video/video_receiver.cpp
    src/video/video_receiver.h
    res/app.rc
)

add_executable(PIPClientMfc WIN32 ${PIP_MFC_SOURCES})

# Ninja 生成器不会像 VS 工程那样自动补 MFC 头文件目录与库，这里按编译器位置显式推导。
get_filename_component(PIP_MFC_CL_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
get_filename_component(PIP_MFC_TOOLSET_DIR "${PIP_MFC_CL_DIR}/../../.." ABSOLUTE)
set(PIP_MFC_ROOT "${PIP_MFC_TOOLSET_DIR}/atlmfc")
target_include_directories(PIPClientMfc PRIVATE "${PIP_MFC_ROOT}/include")
target_link_directories(PIPClientMfc PRIVATE "${PIP_MFC_ROOT}/lib/x64")

target_include_directories(PIPClientMfc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"          # res/resource.h
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_compile_definitions(PIPClientMfc PRIVATE
    PIP_VERSION="${PIP_VERSION_FULL}"
    PIP_VERSION_BASE="${PIP_VERSION_BASE}"
    _AFXDLL
    UNICODE
    _UNICODE
    NOMINMAX
    _WIN32_WINNT=0x0A00)

# 清单由 res/app.rc 以 RT_MANIFEST 嵌入，关闭链接器再生成一份，避免 CVT1100 重复资源。
set_target_properties(PIPClientMfc PROPERTIES LINK_FLAGS "/MANIFEST:NO")
# MFC 提供 wWinMain（mfcs140u.lib）；Unicode 工程必须用 wWinMainCRTStartup，否则 CRT 找 ANSI WinMain。
target_link_options(PIPClientMfc PRIVATE /ENTRY:wWinMainCRTStartup)

target_compile_options(PIPClientMfc PRIVATE
    /W4
    /utf-8
    /permissive-
    /Zc:__cplusplus
    /MP)

target_link_libraries(PIPClientMfc PRIVATE
    comctl32
    gdiplus
    shlwapi
    winhttp
    ws2_32
    ole32
    shell32
    version
    protobuf::libprotobuf
    pip_ffmpeg
    mfc140u
    mfcs140u)

# 生成 protobuf C++ 源码到构建目录；与 Qt 版同样固定 protoc 3.20.3。
add_library(pip_mfc_protocol STATIC
    "${PIP_PROTO_SOURCE_DIR}/client_to_server.proto"
    "${PIP_PROTO_SOURCE_DIR}/server_to_client.proto")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
protobuf_generate(
    TARGET pip_mfc_protocol
    LANGUAGE cpp
    PROTOC_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated"
    IMPORT_DIRS "${PIP_PROTO_SOURCE_DIR}"
    APPEND_PATH)
target_include_directories(pip_mfc_protocol PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(pip_mfc_protocol PUBLIC protobuf::libprotobuf)
add_dependencies(PIPClientMfc pip_mfc_protocol)
target_link_libraries(PIPClientMfc PRIVATE pip_mfc_protocol)

# 运行期资源：欢迎页背景、字体、HUD 兵种图标与模块灯；构建后复制到 assets/。
set(PIP_RUNTIME_ASSETS
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/welcome/arena.jpg"
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/welcome/poster.jpg"
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/fonts/barlow_bold.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/fonts/barlow_medium.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/fonts/noto_sans_sc.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/../resources/icons/module_lamps/statusbar_signallamp_red_single.png")
foreach(pip_team red blue)
    foreach(pip_role heavy infantry_3 infantry_4 aerial sentry dart radar)
        list(APPEND PIP_RUNTIME_ASSETS
            "${CMAKE_CURRENT_SOURCE_DIR}/../resources/icons/robomaster_2027/png/standard/128/${pip_team}_${pip_role}.png")
    endforeach()
endforeach()
add_custom_command(
    TARGET PIPClientMfc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PIPClientMfc>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PIP_RUNTIME_ASSETS}
            "$<TARGET_FILE_DIR:PIPClientMfc>/assets"
    COMMENT "部署 PIP Client MFC 运行期资源")

# FFmpeg 运行库按需复制，方便 IDE 直接启动。
if (PIP_FFMPEG_RUNTIME_FILES)
    add_custom_command(TARGET PIPClientMfc POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PIP_FFMPEG_RUNTIME_FILES}
                "$<TARGET_FILE_DIR:PIPClientMfc>"
        COMMENT "部署 FFmpeg 运行库")
endif()

install(TARGETS PIPClientMfc RUNTIME DESTINATION .)
install(FILES ${PIP_RUNTIME_ASSETS} DESTINATION assets)

message(STATUS "PIP Client MFC: ${PIP_VERSION_FULL}")

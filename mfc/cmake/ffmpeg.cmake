# FFmpeg 7.x 共享开发 SDK 检测；只依赖 C ABI，不引入 Qt。
# 与根目录 cmake/ffmpeg.cmake 使用同一套版本契约，但去掉 Qt kit 回退。

set(PIP_FFMPEG_ROOT "" CACHE PATH "FFmpeg 7 shared development prefix")

find_path(PIP_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
    HINTS "${PIP_FFMPEG_ROOT}/include"
    REQUIRED)

file(READ "${PIP_FFMPEG_INCLUDE_DIR}/libavcodec/version_major.h" PIP_AVCODEC_VERSION)
if (NOT PIP_AVCODEC_VERSION MATCHES "LIBAVCODEC_VERSION_MAJOR[ \t]+61[\r\n]")
    message(FATAL_ERROR "MFC 图传要求 FFmpeg 7.x（libavcodec 61）。")
endif()

add_library(pip_ffmpeg INTERFACE)
target_include_directories(pip_ffmpeg INTERFACE "${PIP_FFMPEG_INCLUDE_DIR}")

foreach(PIP_FFMPEG_COMPONENT avcodec avutil swscale)
    find_library(PIP_${PIP_FFMPEG_COMPONENT}_LIBRARY
        NAMES ${PIP_FFMPEG_COMPONENT}
        HINTS "${PIP_FFMPEG_ROOT}/lib"
        REQUIRED)
    target_link_libraries(pip_ffmpeg INTERFACE "${PIP_${PIP_FFMPEG_COMPONENT}_LIBRARY}")
endforeach()

foreach(pip_component_version "avutil/version.h|LIBAVUTIL_VERSION_MAJOR|59"
        "swscale/version_major.h|LIBSWSCALE_VERSION_MAJOR|8")
    string(REPLACE "|" ";" pip_version_fields "${pip_component_version}")
    list(GET pip_version_fields 0 pip_version_header)
    list(GET pip_version_fields 1 pip_version_macro)
    list(GET pip_version_fields 2 pip_version_major)
    file(READ "${PIP_FFMPEG_INCLUDE_DIR}/lib${pip_version_header}" pip_version_contents)
    if (NOT pip_version_contents MATCHES "${pip_version_macro}[ \t]+${pip_version_major}[\r\n]")
        message(FATAL_ERROR "MFC 图传要求 FFmpeg 7.x（${pip_version_macro}=${pip_version_major}）。")
    endif()
endforeach()

# 运行库目录：优先显式指定，其次 SDK 自带的 bin；不再回退到 Qt kit。
set(PIP_FFMPEG_RUNTIME_DIR "" CACHE PATH "包含 FFmpeg 7 DLL 依赖闭包的目录")
if (PIP_FFMPEG_RUNTIME_DIR)
    set(pip_runtime_directory "${PIP_FFMPEG_RUNTIME_DIR}")
elseif (IS_DIRECTORY "${PIP_FFMPEG_ROOT}/bin")
    set(pip_runtime_directory "${PIP_FFMPEG_ROOT}/bin")
else()
    set(pip_runtime_directory "")
endif()

set(PIP_FFMPEG_RUNTIME_FILES "")
if (pip_runtime_directory)
    file(GLOB PIP_FFMPEG_RUNTIME_FILES "${pip_runtime_directory}/avcodec*.dll"
        "${pip_runtime_directory}/avutil*.dll" "${pip_runtime_directory}/swscale*.dll")
    if (NOT PIP_FFMPEG_RUNTIME_FILES)
        message(WARNING "FFmpeg 运行库目录中没有找到 avcodec/avutil/swscale DLL：${pip_runtime_directory}")
    endif()
else()
    message(WARNING "未找到 FFmpeg DLL 目录；运行前请把 avcodec/avutil/swscale DLL 放到可执行文件旁，"
        "或配置 PIP_FFMPEG_RUNTIME_DIR。")
endif()

cmake_minimum_required(VERSION 3.20)
project(strwClip CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(AMF_SDK_DIR "${CMAKE_SOURCE_DIR}/external/AMF" CACHE PATH "AMF SDK root")
if(NOT EXISTS "${AMF_SDK_DIR}/amf/public/include/core/Factory.h")
  message(FATAL_ERROR "AMF SDK not found. Run: git clone --depth 1 https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git external/AMF")
endif()
set(NVENC_HEADERS_DIR "${CMAKE_SOURCE_DIR}/external/nv-codec-headers/include" CACHE PATH "nv-codec-headers include dir")
if(NOT EXISTS "${NVENC_HEADERS_DIR}/ffnvcodec/nvEncodeAPI.h")
  message(FATAL_ERROR "nv-codec-headers not found. Run: git clone --depth 1 --branch n11.1.5.3 https://github.com/FFmpeg/nv-codec-headers.git external/nv-codec-headers")
endif()

add_executable(strwclip WIN32
  src/main.cpp
  src/config.cpp
  src/engine.cpp
  src/capture.cpp
  src/encoder.cpp
  src/encoder_nvenc.cpp
  src/mp4.cpp
  src/audio.cpp
  src/aac.cpp
  src/ui.cpp
  src/tray.cpp
  src/settings.cpp
  src/games.cpp
  src/upload.cpp
  src/library.cpp
  src/update.cpp
  src/updwarn.cpp
  src/decoder.cpp src/decoder_d3d11.cpp
  src/mp4read.cpp
  src/compress.cpp
  src/clipjobs.cpp
  src/aacdec.cpp
  res/strwclip.rc)
target_include_directories(strwclip PRIVATE "${AMF_SDK_DIR}/amf/public/include" "${NVENC_HEADERS_DIR}")
target_compile_definitions(strwclip PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(strwclip PRIVATE d3d11 dxgi d2d1 dwrite ole32 oleaut32 shell32 user32 gdi32 advapi32 version winhttp bcrypt winmm uuid mfplat mfuuid)

if(MSVC)
  target_compile_options(strwclip PRIVATE /W3 /utf-8)
  set_property(TARGET strwclip PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_link_options(strwclip PRIVATE -municode -mwindows -static)
endif()

add_executable(strwclip-edit WIN32
  src/editor.cpp
  src/mp4read.cpp
  src/decoder.cpp src/decoder_d3d11.cpp
  src/aacdec.cpp
  src/aac.cpp
  src/mp4.cpp
  src/encoder.cpp
  src/encoder_nvenc.cpp
  src/config.cpp
  src/games.cpp
  src/ui.cpp
  res/editor.rc)
target_include_directories(strwclip-edit PRIVATE "${AMF_SDK_DIR}/amf/public/include" "${NVENC_HEADERS_DIR}")
target_compile_definitions(strwclip-edit PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(strwclip-edit PRIVATE d3d11 dxgi d2d1 dwrite ole32 oleaut32 shell32 user32 gdi32 advapi32 version uuid mfplat mfuuid)
if(MSVC)
  target_compile_options(strwclip-edit PRIVATE /W3 /utf-8)
  set_property(TARGET strwclip-edit PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_link_options(strwclip-edit PRIVATE -municode -mwindows -static)
endif()

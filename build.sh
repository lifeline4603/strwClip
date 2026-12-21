#!/bin/sh
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
windres res/strwclip.rc -O coff -o res/strwclip.res.o || exit 1
g++ -std=c++17 -O2 -s -Wall -Wextra -Wno-overloaded-virtual -Wno-cast-function-type -municode -mwindows -static \
    -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS -isystem external/AMF/amf/public/include -isystem external/nv-codec-headers/include \
    src/main.cpp src/config.cpp src/engine.cpp src/capture.cpp src/encoder.cpp src/encoder_nvenc.cpp src/mp4.cpp src/audio.cpp src/aac.cpp \
    src/ui.cpp src/tray.cpp src/settings.cpp src/games.cpp src/upload.cpp src/library.cpp src/update.cpp src/updwarn.cpp src/decoder.cpp src/decoder_d3d11.cpp src/mp4read.cpp src/compress.cpp src/clipjobs.cpp src/aacdec.cpp res/strwclip.res.o -o strwclip.exe \
    -ld3d11 -ldxgi -ld2d1 -ldwrite -lole32 -loleaut32 -lshell32 -luser32 -lgdi32 -ladvapi32 -lversion -lwinhttp -lbcrypt -lwinmm -luuid -lmfplat -lmfuuid

windres res/editor.rc -O coff -o res/editor.res.o || exit 1
g++ -std=c++17 -O2 -s -Wall -Wextra -Wno-overloaded-virtual -Wno-cast-function-type -municode -mwindows -static \
    -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS -isystem external/AMF/amf/public/include -isystem external/nv-codec-headers/include \
    src/editor.cpp src/mp4read.cpp src/decoder.cpp src/decoder_d3d11.cpp src/aacdec.cpp src/aac.cpp src/mp4.cpp src/encoder.cpp src/encoder_nvenc.cpp \
    src/config.cpp src/games.cpp src/ui.cpp res/editor.res.o -o strwclip-edit.exe \
    -ld3d11 -ldxgi -ld2d1 -ldwrite -lole32 -loleaut32 -lshell32 -luser32 -lgdi32 -ladvapi32 -lversion -luuid -lmfplat -lmfuuid

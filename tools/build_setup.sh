#!/bin/sh
# usage: sh tools/build_setup.sh [app.exe] [out.exe] [editor.exe]
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")/.." || exit 1
VERSION=$(sed -n 's/^#define STRWCLIP_VERSION  *"\([0-9.]*\)".*/\1/p' src/version.h)
APP="${1:-strwclip.exe}"
OUT="${2:-dist/strwClip-Setup-$VERSION.exe}"
EDITOR="${3:-strwclip-edit.exe}"
[ -f "$APP" ] || { echo "no $APP: run build.sh first"; exit 1; }
[ -f "$EDITOR" ] || { echo "no $EDITOR: run build.sh first"; exit 1; }
mkdir -p "$(dirname "$OUT")"
RES="${TMPDIR:-/tmp}/strwclip_setup.res.o"
windres -DAPP_EXE="\\\"$APP\\\"" -DEDITOR_EXE="\\\"$EDITOR\\\"" src/setup/setup.rc -O coff -o "$RES" || exit 1
g++ -std=c++17 -O2 -s -Wall -Wextra -Wno-overloaded-virtual -municode -mwindows -static \
    -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS \
    src/setup/setup.cpp src/ui.cpp src/updwarn.cpp "$RES" -o "$OUT" \
    -ld2d1 -ldwrite -lole32 -loleaut32 -lshell32 -luser32 -lgdi32 -ladvapi32 -lwinmm -luuid || exit 1
echo "$OUT"

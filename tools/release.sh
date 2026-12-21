#!/bin/sh
cd "$(dirname "$0")/.." || exit 1
VERSION=$(sed -n 's/^#define STRWCLIP_VERSION  *"\([0-9.]*\)".*/\1/p' src/version.h)
sh build.sh || exit 1
sh tools/build_setup.sh strwclip.exe "dist/strwClip-Setup-$VERSION.exe" strwclip-edit.exe || exit 1
STAGE="dist/strwClip-$VERSION"
rm -rf "$STAGE" "$STAGE.zip"
mkdir -p "$STAGE"
cp strwclip.exe strwclip-edit.exe "$STAGE/"
cp res/README.txt "$STAGE/README.txt"
cp PRIVACY.md "$STAGE/PRIVACY.md"
powershell -NoProfile -Command "Compress-Archive -Path '$STAGE/*' -DestinationPath '$STAGE.zip'" || exit 1
rm -rf "$STAGE"
URL=$(sed -n 's/^#define STRWCLIP_UPDATE_URL  *L"\(.*\)".*/\1/p' src/update_url.local.h 2>/dev/null)
KEY="${STRWCLIP_SIGN_KEY:-$USERPROFILE/.strwclip/update_signing.key}"
if [ -n "$URL" ] && [ -f "$KEY" ]; then
    [ -f tools/bin/updsign.exe ] || { mkdir -p tools/bin && PATH=/c/msys64/mingw64/bin:$PATH g++ -O2 -municode -static tools/updsign.cpp -o tools/bin/updsign.exe -lbcrypt || exit 1; }
    SIG=$(tools/bin/updsign.exe sign "$(cygpath -w "$KEY")" "dist/strwClip-Setup-$VERSION.exe" "$VERSION") || exit 1
    printf '{"version":"%s","url":"%s/strwClip-Setup-%s.exe","sha256":"%s","sig":"%s"}\n' \
        "$VERSION" "${URL%/*}" "$VERSION" "${SIG% *}" "${SIG#* }" > dist/latest.json
    echo "dist/latest.json"
else
    echo "no latest.json (no src/update_url.local.h, or no signing key at $KEY)"
fi
echo "dist/strwClip-Setup-$VERSION.exe"
echo "$STAGE.zip"

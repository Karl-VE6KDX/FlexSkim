#!/bin/sh
# Builds FlexSkim for 64-bit Windows on a Linux PC and makes FlexSkim-<version>-windows.zip.
# Needs: sudo apt install mingw-w64 gfortran-mingw-w64-x86-64 cmake zip nsis osslsigncode
# Also makes FlexSkim-<version>-setup.exe (the installer) when makensis is installed.
# Code signing (optional): with SIGN_PFX=<certificate .pfx> and SIGN_PASS=<its password> set, FlexSkim.exe and the
# installer are signed and time-stamped with osslsigncode (see docs/SIGNING.md). Without them nothing is signed.
set -e
cd "$(dirname "$0")"
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-win -j"$(nproc)" --target flexskim
VER=$(sed -n 's/^project(flexskim VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
OUT=build-win/FlexSkim-$VER-windows
rm -rf "$OUT" "$OUT.zip"
mkdir -p "$OUT"
cp build-win/FlexSkim.exe build-win/libfftw3f-3.dll third_party/onnxruntime/win64/onnxruntime.dll "$OUT/"
x86_64-w64-mingw32-strip "$OUT/FlexSkim.exe"
sign() { # sign file in place
    [ -n "$SIGN_PFX" ] || return 0
    TS="${SIGN_TS:-http://timestamp.digicert.com}"  # SIGN_TS=none: no time stamp (tests only)
    if [ "$TS" = none ]; then set -- "$1"; else set -- "$1" -ts "$TS"; fi
    F=$1; shift
    osslsigncode sign -pkcs12 "$SIGN_PFX" -pass "$SIGN_PASS" -n "FlexSkim" -i "https://github.com/Karl-VE6KDX/FlexSkim" \
        -h sha256 "$@" -in "$F" -out "$F.signed" && mv "$F.signed" "$F"
    set -- "$F"
    echo "Signed $F"
}
sign "$OUT/FlexSkim.exe"
cp packaging/windows/README-Windows.txt "$OUT/README.txt"
cp CHANGELOG.md "$OUT/CHANGELOG.txt"
cp web/help.html "$OUT/HELP.html"
cp third_party/win64/FFTW-COPYRIGHT.txt "$OUT/"
cp third_party/onnxruntime/LICENSE "$OUT/ONNXRUNTIME-LICENSE.txt"
cp third_party/onnxruntime/ThirdPartyNotices.txt "$OUT/ONNXRUNTIME-ThirdPartyNotices.txt"
cp third_party/deepcw/LICENSE "$OUT/DEEPCW-LICENSE.txt"
cp third_party/ft8_lib/LICENSE "$OUT/FT8_LIB-LICENSE.txt"
cp third_party/fst4/LICENSE "$OUT/WSJTX-LICENSE.txt"
cp web/src/vendor/LEAFLET-LICENSE.txt "$OUT/LEAFLET-LICENSE.txt"
cp LICENSE "$OUT/LICENSE.txt"
(cd build-win && zip -qr "FlexSkim-$VER-windows.zip" "FlexSkim-$VER-windows")
echo "Built $OUT.zip"
if command -v makensis >/dev/null 2>&1; then
    STAGE=build-win/nsis-stage
    rm -rf "$STAGE" && cp -r "$OUT" "$STAGE" && cp packaging/windows/flexskim.ico "$STAGE/"
    SETUP="$(pwd)/build-win/FlexSkim-$VER-setup.exe"
    makensis -V2 -DVERSION="$VER" -DSRC="$(pwd)/$STAGE" -DOUT="$SETUP" packaging/windows/installer.nsi
    sign "$SETUP"
    echo "Built build-win/FlexSkim-$VER-setup.exe"
fi

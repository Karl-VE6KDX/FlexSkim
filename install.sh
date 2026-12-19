#!/bin/sh
# FlexSkim installer for Debian, Ubuntu, Linux Mint and Raspberry Pi OS.
# Usage: unpack flexskim.tar.gz, then run:  sh install.sh
# It installs the build tools and libraries, builds FlexSkim, makes a .deb package and installs it.
# FlexSkim then runs as a background service and starts on every boot. Remove with: sudo apt remove flexskim
set -e
cd "$(dirname "$0")"
echo "== Installing build tools and libraries (asks for your password) =="
sudo apt-get update
sudo apt-get install -y build-essential gfortran cmake libfftw3-dev libcurl4-openssl-dev dpkg-dev
echo "== Building FlexSkim =="
rm -rf build-pkg
cmake -S . -B build-pkg -DCMAKE_BUILD_TYPE=Release
cmake --build build-pkg -j"$(nproc)"
./build-pkg/test_core >/dev/null && echo "self-test passed"
echo "== Making the package =="
(cd build-pkg && cpack >/dev/null)
DEB=$(ls build-pkg/flexskim_*.deb | head -n1)
cp "$DEB" .
echo "== Installing $(basename "$DEB") =="
sudo apt-get install -y "./$(basename "$DEB")"
# Carry over settings from an earlier run from the terminal.
OLD="$HOME/.config/flexskim/flexskim.conf"
NEW=/var/lib/flexskim/.config/flexskim/flexskim.conf
if [ -f "$OLD" ] && ! sudo test -f "$NEW"; then
    sudo install -D -o flexskim -g flexskim -m 644 "$OLD" "$NEW"
    sudo systemctl restart flexskim.service 2>/dev/null || true
    echo "Copied your settings from $OLD"
fi
echo "Done. The package $(basename "$DEB") was kept here; you can copy it to another computer of the same type"
echo "and install it there with: sudo apt install ./$(basename "$DEB")"

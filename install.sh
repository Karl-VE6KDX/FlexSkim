#!/bin/sh
# OctoSkim installer for Debian, Ubuntu, Linux Mint and Raspberry Pi OS.
# Usage: unpack octoskim.tar.gz, then run:  sh install.sh
# It installs the build tools and libraries, builds OctoSkim, makes a .deb package and installs it.
# OctoSkim then runs as a background service and starts on every boot. Remove with: sudo apt remove octoskim
set -e
cd "$(dirname "$0")"
echo "== Installing build tools and libraries (asks for your password) =="
sudo apt-get update
sudo apt-get install -y build-essential gfortran cmake libfftw3-dev libcurl4-openssl-dev dpkg-dev
echo "== Building OctoSkim =="
rm -rf build-pkg
cmake -S . -B build-pkg -DCMAKE_BUILD_TYPE=Release
cmake --build build-pkg -j"$(nproc)"
./build-pkg/test_core >/dev/null && echo "self-test passed"
echo "== Making the package =="
(cd build-pkg && cpack >/dev/null)
DEB=$(ls build-pkg/octoskim_*.deb | head -n1)
cp "$DEB" .
echo "== Installing $(basename "$DEB") =="
sudo apt-get install -y "./$(basename "$DEB")"
# Carry over settings from an earlier run from the terminal.
OLD="$HOME/.config/octoskim/octoskim.conf"
[ -f "$OLD" ] || OLD="$HOME/.config/flexskim/flexskim.conf"   # OctoSkim was called FlexSkim up to 0.31.0
NEW=/var/lib/octoskim/.config/octoskim/octoskim.conf
if [ -f "$OLD" ] && ! sudo test -f "$NEW"; then
    sudo install -D -o octoskim -g octoskim -m 644 "$OLD" "$NEW"
    sudo systemctl restart octoskim.service 2>/dev/null || true
    echo "Copied your settings from $OLD"
fi
echo "Done. The package $(basename "$DEB") was kept here; you can copy it to another computer of the same type"
echo "and install it there with: sudo apt install ./$(basename "$DEB")"

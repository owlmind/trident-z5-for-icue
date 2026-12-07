#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Packs a built tree into dist/TridentZ5ForIcue-<version>.zip.
#   scripts/package.sh <build dir with tz5svc.exe and TridentZ5ForIcue.dll>
set -eu
build=${1:?build dir}
root=$(cd "$(dirname "$0")/.." && pwd)
version=$(sed -n 's/#define TZ5_VERSION_STRING "\(.*\)"/\1/p' "$root/src/common/version.h")
stage=$(mktemp -d)
pkg="$stage/TridentZ5ForIcue-$version"
mkdir -p "$pkg/images/dimm"
cp "$build/tz5svc.exe" "$build/TridentZ5ForIcue.dll" "$pkg/"
cp "$root"/assets/images/dimm/*.png "$pkg/images/dimm/"
cp "$root/dist/service.example.ini" "$root/dist/plugin.example.ini" "$pkg/"
cp "$root/scripts/install.ps1" "$root/scripts/uninstall.ps1" "$pkg/"
cp "$root/README.md" "$root/LICENSE" "$root/THIRD_PARTY.md" "$pkg/"
mkdir -p "$root/dist"
(cd "$stage" && zip -qr "$root/dist/TridentZ5ForIcue-$version.zip" "TridentZ5ForIcue-$version")
rm -rf "$stage"
echo "$root/dist/TridentZ5ForIcue-$version.zip"

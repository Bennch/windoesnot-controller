#!/bin/bash
# Build daemon + GUI and stage the package tree (never installs to the host).
#   packaging/build-stage.sh [/tmp/wdn-stage]
# Then, as root:  packaging/host-install.sh install /tmp/wdn-stage
set -euo pipefail
src=$(cd "$(dirname "$0")/.." && pwd)
stage=${1:-/tmp/wdn-stage}
build=${WDN_BUILD_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/windoesnot-controller-build}
# The Makefile has no header dependencies: a changed dstx.h (shared memory layout!) would leave
# stale objects in daemon and bridge, so always rebuild them from scratch.
make -C "$src/dstx" clean-dynamic
make -C "$src/dstx" dynamic-core dynamic-bridge
[ -f "$build/build.ninja" ] || meson setup "$build" "$src/dstx-gui" --prefix=/usr
ninja -C "$build"
rm -rf "$stage"
bash "$src/packaging/stage.sh" "$stage" "$build"
echo "staged $(find "$stage" -type f | wc -l) files in $stage"

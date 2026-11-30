#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH="${1:-x86_64}"
case "$ARCH" in
  x86_64) TOOLCHAIN="$ROOT/cmake/toolchains/qnx8-x86_64.cmake" ;;
  aarch64le) TOOLCHAIN="$ROOT/cmake/toolchains/qnx8-aarch64le.cmake" ;;
  *) echo "Usage: $0 [x86_64|aarch64le]" >&2; exit 2 ;;
esac
if [[ -z "${QNX_HOST:-}" || -z "${QNX_TARGET:-}" ]]; then
  echo "QNX_HOST and QNX_TARGET are not set. Source the QNX SDP 8.0 qnxsdp-env.sh first." >&2
  exit 2
fi
if [[ ! -x "$QNX_HOST/usr/bin/qcc" || ! -x "$QNX_HOST/usr/bin/q++" ]]; then
  echo "QNX C/C++ compilers were not found under QNX_HOST=$QNX_HOST" >&2
  exit 2
fi
for path in "$QNX_TARGET/usr/include/json-c/json.h" "$QNX_TARGET/usr/include/curl/curl.h"; do
  if [[ ! -f "$path" ]]; then
    echo "Missing QNX target dependency: $path" >&2
    echo "Install/port QNX-compatible json-c and libcurl into the QNX target sysroot first." >&2
    exit 2
  fi
done
BUILD_DIR="${BUILD_DIR:-$ROOT/build/qnx-$ARCH}"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
echo "QNX $ARCH build complete: $BUILD_DIR"

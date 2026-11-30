#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/host-release}"
RUN_DIR="$ROOT/.run/validation"

command -v cmake >/dev/null || { echo "cmake is required" >&2; exit 2; }
command -v python3 >/dev/null || { echo "python3 is required" >&2; exit 2; }
command -v node >/dev/null || { echo "node is required for the JavaScript syntax check" >&2; exit 2; }
python3 -c 'import playwright.sync_api' >/dev/null 2>&1 || {
  echo "Playwright is required. Install requirements-dev.txt and run 'python3 -m playwright install chromium'." >&2
  exit 2
}

# Prefer an installed system Chromium when available. Otherwise Playwright uses
# its managed browser downloaded by `python3 -m playwright install chromium`.
if [[ -z "${PLAYWRIGHT_CHROMIUM_EXECUTABLE:-}" ]]; then
  for browser_name in chromium chromium-browser google-chrome; do
    if command -v "$browser_name" >/dev/null 2>&1; then
      export PLAYWRIGHT_CHROMIUM_EXECUTABLE="$(command -v "$browser_name")"
      break
    fi
  done
fi

# Use an isolated validation state directory so repeated runs do not depend on
# operator decisions/scenarios from a developer's interactive session.
export BS_STATE_DIR="$RUN_DIR/state"
export BS_SNAPSHOT_ARCHIVE="$RUN_DIR/station_snapshots.jsonl"
export BS_HTTP_PORT="${BS_HTTP_PORT:-8787}"
export BS_HTTP_BIND_ADDRESS="127.0.0.1"
mkdir -p "$RUN_DIR"
rm -rf "$BS_STATE_DIR" "$BS_SNAPSHOT_ARCHIVE" "$BS_SNAPSHOT_ARCHIVE.bak"

"$ROOT/scripts/stop-local.sh" >/dev/null 2>&1 || true
"$ROOT/scripts/build-local.sh"
ctest --test-dir "$BUILD_DIR" --output-on-failure
node --check "$ROOT/frontend/js/app.js"
python3 -m py_compile "$ROOT/tests"/*.py "$ROOT/scripts"/*.py

cleanup() { "$ROOT/scripts/stop-local.sh" >/dev/null 2>&1 || true; }
trap cleanup EXIT
export BS_MODE="${BS_MODE:-demo}"
"$ROOT/scripts/start-local.sh"
python3 "$ROOT/tests/smoke_test.py"
python3 "$ROOT/tests/ui_visual_qa.py"
echo "Bike Station host validation complete. QNX target verification is a separate gate requiring the QNX SDP 8.0 toolchain/sysroot."

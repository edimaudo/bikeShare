#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RUN_DIR="$ROOT/.run"
if [[ ! -f "$RUN_DIR/pids" ]]; then echo "Bike Station is not running (no PID file)."; exit 0; fi
read -r P1 P2 P3 P4 < "$RUN_DIR/pids"
for pid in "$P4" "$P3" "$P2" "$P1"; do kill "$pid" 2>/dev/null || true; done
sleep 0.4
for pid in "$P4" "$P3" "$P2" "$P1"; do kill -9 "$pid" 2>/dev/null || true; done
rm -f "$RUN_DIR/pids"
echo "Bike Station processes stopped."

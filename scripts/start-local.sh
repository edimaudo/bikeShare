#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/host-release}"
RUN_DIR="$ROOT/.run"
mkdir -p "$RUN_DIR/logs"
if [[ ! -x "$BUILD_DIR/gbfs_ingest" ]]; then
  echo "Binaries not found. Run scripts/build-local.sh first." >&2
  exit 1
fi
if [[ -f "$RUN_DIR/pids" ]]; then
  echo "Bike Station appears to be running. Run scripts/stop-local.sh first." >&2
  exit 1
fi
export BS_DEMO_FILE="$ROOT/data/demo/network.json"
export BS_FRONTEND_DIR="$ROOT/frontend"
export BS_MODE="${BS_MODE:-demo}"
export BS_HTTP_PORT="${BS_HTTP_PORT:-8787}"
export BS_HTTP_BIND_ADDRESS="${BS_HTTP_BIND_ADDRESS:-127.0.0.1}"
export BS_SNAPSHOT_ARCHIVE="${BS_SNAPSHOT_ARCHIVE:-$ROOT/data/snapshots/station_snapshots.jsonl}"
export BS_DEMAND_MODEL="${BS_DEMAND_MODEL:-$ROOT/data/models/demand_model.json}"
export BS_TIMEZONE="${BS_TIMEZONE:-America/Toronto}"
export BS_REBALANCE_VEHICLE_CAPACITY="${BS_REBALANCE_VEHICLE_CAPACITY:-8}"
export BS_STATE_DIR="${BS_STATE_DIR:-$RUN_DIR/state}"

if [[ "$BS_MODE" == "demo" ]]; then
  "$BUILD_DIR/gbfs_ingest" --demo --demo-file "$BS_DEMO_FILE" --interval 10 >"$RUN_DIR/logs/gbfs_ingest.log" 2>&1 &
else
  "$BUILD_DIR/gbfs_ingest" --demo-file "$BS_DEMO_FILE" --interval 30 >"$RUN_DIR/logs/gbfs_ingest.log" 2>&1 &
fi
P1=$!
"$BUILD_DIR/smart_dock_sim" --period-ms 100 >"$RUN_DIR/logs/smart_dock_sim.log" 2>&1 &
P2=$!
"$BUILD_DIR/surge_opt_engine" --interval-ms 1000 >"$RUN_DIR/logs/surge_opt_engine.log" 2>&1 &
P3=$!
"$BUILD_DIR/bike_station_ui" --port "$BS_HTTP_PORT" --bind-address "$BS_HTTP_BIND_ADDRESS" >"$RUN_DIR/logs/bike_station_ui.log" 2>&1 &
P4=$!
printf '%s\n' "$P1 $P2 $P3 $P4" > "$RUN_DIR/pids"

ready=false
for _ in $(seq 1 100); do
  if python3 - "$BS_HTTP_PORT" <<'PY'
import json, sys, urllib.request
try:
    base = f"http://127.0.0.1:{sys.argv[1]}"
    with urllib.request.urlopen(base + "/api/v1/health", timeout=0.4) as r:
        data = json.load(r)
    if not (data.get("analytics_ready") and data.get("simulator_ready")):
        raise SystemExit(1)
    request = urllib.request.Request(base + "/api/v1/simulator/commands", data=b'{"action":"ping"}', headers={"Content-Type":"application/json"}, method="POST")
    with urllib.request.urlopen(request, timeout=0.4) as r:
        ping = json.load(r)
    raise SystemExit(0 if ping.get("ok") and ping.get("ready") else 1)
except Exception:
    raise SystemExit(1)
PY
  then ready=true; break; fi
  sleep 0.2
done
if [[ "$ready" != true ]]; then
  echo "Bike Station failed readiness checks. Process logs follow:" >&2
  for f in "$RUN_DIR"/logs/*.log; do echo "--- $f" >&2; tail -40 "$f" >&2 || true; done
  "$ROOT/scripts/stop-local.sh" || true
  exit 1
fi
printf '\nBike Station processes started and readiness checks passed.\n'
printf 'Mode: %s\n' "$BS_MODE"
printf 'Bind: %s:%s\n' "$BS_HTTP_BIND_ADDRESS" "$BS_HTTP_PORT"
printf 'Dashboard: http://127.0.0.1:%s\n' "$BS_HTTP_PORT"
printf 'Logs: %s/logs\n' "$RUN_DIR"
printf '\nTo stop: scripts/stop-local.sh\n'

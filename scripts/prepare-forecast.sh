#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ $# -lt 1 ]]; then
  echo "Usage: scripts/prepare-forecast.sh <Toronto trip CSV|ZIP|directory> [additional CSV|ZIP|directory ...]" >&2
  echo "Optional dependency: python3 -m pip install -r requirements-ml.txt" >&2
  exit 2
fi
python3 "$ROOT/scripts/import_ridership.py" "$@" --output-dir "$ROOT/data/historical" --timezone America/Toronto
python3 "$ROOT/scripts/train_demand_model.py" \
  --hourly "$ROOT/data/historical/hourly_network.csv" \
  --station-profiles "$ROOT/data/historical/station_profiles.json" \
  --station-hourly "$ROOT/data/historical/station_hourly.csv" \
  --model-output "$ROOT/data/models/demand_model.json" \
  --report-output "$ROOT/data/models/training_report.json"
echo
echo "Demand model generated. Restart Bike Station to load it: scripts/stop-local.sh && scripts/start-local.sh"

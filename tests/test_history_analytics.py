#!/usr/bin/env python3
"""Integration tests for persistent history, separate 15/30m velocities and dead-zone metrics."""
from __future__ import annotations

import json
import os
import pathlib
import socket
import subprocess
import tempfile
import time
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
BIN = ROOT / "build/host-release"


def write_json(path: pathlib.Path, value: object) -> None:
    path.write_text(json.dumps(value), encoding="utf-8")


def get_json(url: str) -> dict:
    with urllib.request.urlopen(url, timeout=2) as response:
        return json.loads(response.read().decode("utf-8"))


def stop(proc: subprocess.Popen | None) -> None:
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=2)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=2)


def main() -> None:
    now = int(time.time())
    with tempfile.TemporaryDirectory(prefix="bike-station-history-") as td:
        folder = pathlib.Path(td)
        archive = folder / "history" / "station_snapshots.jsonl"
        archive.parent.mkdir(parents=True)
        # Thirty minutes of persisted observations, one observation per minute.
        with archive.open("w", encoding="utf-8") as output:
            for index in range(30):
                epoch = now - 1800 + index * 60
                row = {
                    "snapshot_epoch": epoch,
                    "source": "gbfs_live",
                    "stations": [
                        {"station_id": "TREND", "available_bikes": 80-index, "available_docks": 90-2*index, "is_installed": True, "data_quality": "fresh"},
                        {"station_id": "ZERO", "available_bikes": 0, "available_docks": 0, "is_installed": True, "data_quality": "fresh"},
                        {"station_id": "STALE", "available_bikes": 12, "available_docks": 80, "is_installed": True, "data_quality": "fresh"},
                    ],
                }
                output.write(json.dumps(row, separators=(",", ":")) + "\n")

        discovery = {"last_updated": now, "ttl": 1, "version": "3.0", "data": {"en": {"feeds": [
            {"name": "station_information", "url": "station_information.json"},
            {"name": "station_status", "url": "station_status.json"},
        ]}}}
        info = {"last_updated": now, "ttl": 1, "version": "3.0", "data": {"stations": [
            {"station_id": "TREND", "name": "Trend Station", "lat": 43.645, "lon": -79.38, "capacity": 200},
            {"station_id": "ZERO", "name": "Dead Zone Station", "lat": 43.646, "lon": -79.381, "capacity": 100},
            {"station_id": "STALE", "name": "Stale Station", "lat": 43.647, "lon": -79.382, "capacity": 100},
            {"station_id": "OFFLINE", "name": "Offline Station", "lat": 43.648, "lon": -79.383, "capacity": 100},
        ]}}
        status = {"last_updated": now, "ttl": 1, "version": "3.0", "data": {"stations": [
            {"station_id": "TREND", "last_reported": now, "num_vehicles_available": 50, "num_docks_available": 30, "is_installed": True, "is_renting": True, "is_returning": True},
            {"station_id": "ZERO", "last_reported": now, "num_vehicles_available": 0, "num_docks_available": 0, "is_installed": True, "is_renting": True, "is_returning": True},
            {"station_id": "STALE", "last_reported": now-600, "num_vehicles_available": 12, "num_docks_available": 80, "is_installed": True, "is_renting": True, "is_returning": True},
            {"station_id": "OFFLINE", "last_reported": now, "num_vehicles_available": 0, "num_docks_available": 0, "is_installed": True, "is_renting": False, "is_returning": False},
        ]}}
        write_json(folder / "gbfs.json", discovery)
        write_json(folder / "station_information.json", info)
        write_json(folder / "station_status.json", status)
        snapshot_output = folder / "snapshot.json"
        ingest = subprocess.run([
            str(BIN / "gbfs_ingest"), "--once", "--no-version-fallback",
            "--discovery-url", f"file://{folder / 'gbfs.json'}",
            "--snapshot-output", str(snapshot_output),
        ], cwd=ROOT, capture_output=True, text=True, timeout=10)
        assert ingest.returncode == 0, ingest.stdout + ingest.stderr

        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]

        env = os.environ.copy()
        env["BS_SNAPSHOT_ARCHIVE"] = str(archive)
        env["BS_FRONTEND_DIR"] = str(ROOT / "frontend")
        procs: list[subprocess.Popen] = []
        try:
            procs.append(subprocess.Popen([str(BIN / "smart_dock_sim"), "--period-ms", "100"], cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            procs.append(subprocess.Popen([str(BIN / "surge_opt_engine"), "--interval-ms", "250"], cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            procs.append(subprocess.Popen([str(BIN / "bike_station_ui"), "--port", str(port), "--bind-address", "127.0.0.1"], cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            base = f"http://127.0.0.1:{port}"
            for _ in range(60):
                try:
                    health = get_json(base + "/api/v1/health")
                    if health.get("analytics_ready") and health.get("simulator_ready"):
                        break
                except Exception:
                    pass
                time.sleep(0.1)
            else:
                raise AssertionError("Analytics/UI services did not become ready")

            analytics = get_json(base + "/api/v1/analytics")
            assert analytics["history_persistence"] in ("enabled", "restored")
            assert analytics["history_coverage_minutes"] >= 29.0
            assert analytics["history_network_samples"] >= 30
            assert set(("15m", "1h", "6h", "24h")).issubset(analytics["trends"].keys())
            assert len(analytics["trends"]["15m"]) >= 10
            assert len(analytics["trends"]["1h"]) >= 20

            trend = next(item for item in analytics["stations"] if item["station_id"] == "TREND")
            assert abs(trend["bike_velocity_15m_per_min"] + 1.0) < 0.02, trend
            assert abs(trend["bike_velocity_30m_per_min"] + 1.0) < 0.02, trend
            assert abs(trend["dock_velocity_15m_per_min"] + 2.0) < 0.02, trend
            assert abs(trend["dock_velocity_30m_per_min"] + 2.0) < 0.02, trend
            assert trend["history_observations"] >= 30

            zero = next(item for item in analytics["stations"] if item["station_id"] == "ZERO")
            assert zero["minutes_at_zero_bikes_24h"] >= 29.0, zero
            assert zero["minutes_at_zero_docks_24h"] >= 29.0, zero
            assert zero["currently_empty_minutes"] >= 29.0, zero
            assert zero["currently_full_minutes"] >= 29.0, zero
            assert analytics["currently_empty_station_count"] == 1, analytics["currently_empty_station_count"]
            assert analytics["currently_full_station_count"] == 1, analytics["currently_full_station_count"]
            assert analytics["stale_count"] == 1 and analytics["incomplete_count"] == 0
            offline = next(item for item in analytics["stations"] if item["station_id"] == "OFFLINE")
            assert offline["risk"] == "unavailable"
            assert analytics["currently_empty_station_count"] == 1, "a station not accepting rentals must not be counted as an empty-bike dead zone"
            assert analytics["currently_full_station_count"] == 1, "a station not accepting returns must not be counted as a full-dock dead zone"

            stale = next(item for item in analytics["stations"] if item["station_id"] == "STALE")
            assert stale["data_quality"] == "stale"
            assert stale["risk"] == "unknown" and stale["risk_type"] == "insufficient_data"
            assert stale["minutes_to_empty"] is None and stale["minutes_to_full"] is None
            assert analytics["stale_count"] >= 1

            # Restart analytics and verify that the persisted archive restores the same history.
            stop(procs[1])
            procs[1] = subprocess.Popen([str(BIN / "surge_opt_engine"), "--interval-ms", "250"], cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for _ in range(40):
                time.sleep(0.15)
                analytics_after_restart = get_json(base + "/api/v1/analytics")
                if analytics_after_restart.get("history_network_samples", 0) >= 30:
                    break
            assert analytics_after_restart["history_network_samples"] >= 30
            assert len(analytics_after_restart["trends"]["24h"]) >= 30
        finally:
            for proc in reversed(procs):
                stop(proc)

    print("History analytics tests passed: archive restore, independent 15m/30m rates, trend ranges, zero-bike/zero-dock duration and stale-data suppression.")


if __name__ == "__main__":
    main()

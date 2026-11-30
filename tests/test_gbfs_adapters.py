#!/usr/bin/env python3
"""Offline contract tests for Bike Share Toronto GBFS v3, v2.3 and legacy v1."""
from __future__ import annotations

import json
import os
import pathlib
import subprocess
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
BINARY = ROOT / "build/host-release/gbfs_ingest"


def write_json(path: pathlib.Path, value: object) -> None:
    path.write_text(json.dumps(value), encoding="utf-8")


def run_fixture(version: str, age_seconds: int = 0) -> dict:
    now = int(time.time()) - age_seconds
    with tempfile.TemporaryDirectory(prefix="bike-station-gbfs-") as td:
        folder = pathlib.Path(td)
        if version == "3.0":
            discovery = {
                "last_updated": now,
                "ttl": 1,
                "version": "3.0",
                "data": {"en": {"feeds": [
                    {"name": "station_information", "url": "station_information.json"},
                    {"name": "station_status", "url": "station_status.json"},
                    {"name": "system_regions", "url": "system_regions.json"},
                    {"name": "vehicle_types", "url": "vehicle_types.json"},
                ]}},
            }
            info = {"last_updated": now, "ttl": 1, "version": "3.0", "data": {"stations": [
                {"station_id": "V3-1", "name": [{"language": "fr", "text": "Gare"}, {"language": "en", "text": "Union Station"}],
                 "lat": 43.645, "lon": -79.38, "capacity": 20, "region_id": "R1"},
                {"station_id": "INVALID", "name": "Bad coordinates", "lat": 190, "lon": 0, "capacity": 10},
            ]}}
            status = {"last_updated": now, "ttl": 1, "version": "3.0", "data": {"stations": [
                {"station_id": "V3-1", "last_reported": now, "num_vehicles_available": 5,
                 "num_docks_available": 12, "num_vehicles_disabled": 1, "num_docks_disabled": 2,
                 "is_installed": True, "is_renting": True, "is_returning": True,
                 "vehicle_types_available": [
                     {"vehicle_type_id": "MECH", "count": 3},
                     {"vehicle_type_id": "EBIKE", "count": 2},
                 ]},
                {"station_id": "ORPHAN", "last_reported": now, "num_vehicles_available": 1, "num_docks_available": 1},
            ]}}
            regions = {"last_updated": now, "ttl": 3600, "version": "3.0", "data": {"regions": [
                {"region_id": "R1", "name": [{"language": "en", "text": "Downtown"}]}
            ]}}
            vehicles = {"last_updated": now, "ttl": 3600, "version": "3.0", "data": {"vehicle_types": [
                {"vehicle_type_id": "MECH", "form_factor": "bicycle", "propulsion_type": "human", "name": [{"language": "en", "text": "Mechanical"}]},
                {"vehicle_type_id": "EBIKE", "form_factor": "bicycle", "propulsion_type": "electric_assist", "name": [{"language": "en", "text": "E-bike"}]},
            ]}}
        elif version == "2.3":
            discovery = {"last_updated": now, "ttl": 60, "version": "2.3", "data": {"en": {"feeds": [
                {"name": "station_information", "url": "station_information.json"},
                {"name": "station_status", "url": "station_status.json"},
            ]}}}
            info = {"last_updated": now, "ttl": 60, "version": "2.3", "data": {"stations": [
                {"station_id": "V23-1", "name": "Dundas Square", "lat": 43.656, "lon": -79.38, "capacity": 15}
            ]}}
            status = {"last_updated": now, "ttl": 60, "version": "2.3", "data": {"stations": [
                {"station_id": "V23-1", "last_reported": now, "num_bikes_available": 6,
                 "num_docks_available": 9, "num_bikes_disabled": 0, "num_docks_disabled": 0,
                 "is_installed": True, "is_renting": True, "is_returning": True}
            ]}}
            regions, vehicles = None, None
        else:
            # Legacy discovery uses language-nested feeds and space-separated names.
            discovery = {"last_updated": now, "ttl": 60, "version": "1.1", "data": {"en": {"feeds": [
                {"name": "station information", "url": "station_information.json"},
                {"name": "station status", "url": "station_status.json"},
                {"name": "system regions", "url": "system_regions.json"},
            ]}}}
            info = {"last_updated": now, "ttl": 60, "data": {"en": {"stations": [
                {"id": "V11-1", "name": "Sherbourne / Carlton", "lat": 43.662, "long": -79.37, "capacity": 14}
            ]}}}
            status = {"last_updated": now, "ttl": 60, "data": {"en": {"stations": [
                {"id": "V11-1", "lastCommWithServer": now * 1000, "nbBikes": 4, "nbEmptyDocks": 10,
                 "installed": True, "public": True}
            ]}}}
            regions = {"last_updated": now, "ttl": 3600, "data": {"en": {"regions": [
                {"region_id": "R2", "name": "Old Town"}
            ]}}}
            vehicles = None
        write_json(folder / "gbfs.json", discovery)
        write_json(folder / "station_information.json", info)
        write_json(folder / "station_status.json", status)
        if regions is not None:
            write_json(folder / "system_regions.json", regions)
        if vehicles is not None:
            write_json(folder / "vehicle_types.json", vehicles)
        out = folder / "snapshot.json"
        env = os.environ.copy()
        env["BS_DISCOVERY_URL"] = f"file://{folder / 'gbfs.json'}"
        completed = subprocess.run(
            [str(BINARY), "--once", "--discovery-url", f"file://{folder / 'gbfs.json'}", "--no-version-fallback", "--snapshot-output", str(out)],
            cwd=ROOT, env=env, capture_output=True, text=True, timeout=10,
        )
        if completed.returncode != 0:
            raise AssertionError(f"GBFS {version} adapter failed: {completed.stdout}\n{completed.stderr}")
        return json.loads(out.read_text(encoding="utf-8"))


def main() -> None:
    v3 = run_fixture("3.0")
    assert v3["gbfs_version"] == "3.0"
    assert v3["station_count"] == 1
    s = v3["stations"][0]
    assert s["station_id"] == "V3-1" and s["name"] == "Union Station"
    assert s["region"] == "Downtown"
    assert s["available_mechanical_bikes"] == 3
    assert s["available_ebikes"] == 2
    assert s["available_docks"] == 12 and s["disabled_docks"] == 2
    assert s["is_renting"] and s["is_returning"] and s["data_quality"] == "fresh"
    assert v3["rejected_station_information"] == 1
    assert v3["unmatched_status_records"] == 1

    v23 = run_fixture("2.3")
    assert v23["gbfs_version"] == "2.3"
    s = v23["stations"][0]
    assert s["station_id"] == "V23-1" and s["available_bikes"] == 6 and s["available_docks"] == 9
    assert s["data_quality"] == "fresh"

    v1 = run_fixture("1.1")
    assert v1["gbfs_version"] == "1.1"
    s = v1["stations"][0]
    assert s["station_id"] == "V11-1" and s["available_bikes"] == 4 and s["available_docks"] == 10
    assert v1["system_region_count"] == 1
    assert s["data_quality"] == "fresh" and s["last_reported"]

    stale = run_fixture("3.0", age_seconds=480)
    assert stale["stations"][0]["data_quality"] == "stale"
    print("GBFS adapter tests passed: v3.0, v2.3, legacy v1.1, vehicle types, regions and validation.")


if __name__ == "__main__":
    main()

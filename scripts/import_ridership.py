#!/usr/bin/env python3
"""Import City of Toronto Bike Share trip CSV/ZIP files into hourly aggregates.

Only station IDs and trip timestamps are retained. Rider, bike and trip identifiers
are used only for validation/deduplication and are not written to the output.
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import io
import json
import re
import sys
import zipfile
from collections import defaultdict
from pathlib import Path
from typing import Iterator, TextIO
from zoneinfo import ZoneInfo

ALIASES = {
    "trip_id": {"tripid", "tripidentifier"},
    "duration": {"tripduration", "tripdurationseconds", "durationseconds"},
    "start_station": {"tripstartstationid", "startstationid", "fromstationid", "startstation"},
    "start_time": {"tripstarttime", "starttime", "startdatetime", "tripstartdatetime"},
    "end_station": {"tripendstationid", "endstationid", "tostationid", "endstation"},
    "end_time": {"tripendtime", "endtime", "enddatetime", "tripenddatetime"},
}


def norm_header(value: str) -> str:
    return re.sub(r"[^a-z0-9]", "", (value or "").strip().lower())


def resolve_columns(headers: list[str]) -> dict[str, str]:
    normalized = {norm_header(h): h for h in headers if h}
    result: dict[str, str] = {}
    for key, aliases in ALIASES.items():
        match = next((normalized[a] for a in aliases if a in normalized), None)
        if match:
            result[key] = match
    required = {"start_station", "start_time", "end_station", "end_time"}
    missing = required - result.keys()
    if missing:
        raise ValueError("Missing required columns: " + ", ".join(sorted(missing)) + "; found: " + ", ".join(headers))
    return result


def normalize_station_id(value: str) -> str:
    value = (value or "").strip()
    if not value:
        return ""
    if re.fullmatch(r"\d+\.0+", value):
        value = value.split(".", 1)[0]
    return value


def parse_timestamp(value: str, timezone: ZoneInfo) -> dt.datetime | None:
    value = (value or "").strip()
    if not value:
        return None
    parsed = None
    try:
        parsed = dt.datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        for fmt in (
            "%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%m/%d/%Y %H:%M:%S",
            "%m/%d/%Y %H:%M", "%Y/%m/%d %H:%M:%S", "%Y/%m/%d %H:%M",
        ):
            try:
                parsed = dt.datetime.strptime(value, fmt)
                break
            except ValueError:
                continue
    if parsed is None:
        return None
    if parsed.tzinfo is not None:
        parsed = parsed.astimezone(timezone).replace(tzinfo=None)
    # Toronto source timestamps without offsets are interpreted as local wall time.
    return parsed


def iter_csv_stream(stream: TextIO, source_name: str) -> Iterator[tuple[str, int, dict[str, str]]]:
    reader = csv.DictReader(stream)
    if not reader.fieldnames:
        return
    columns = resolve_columns(reader.fieldnames)
    for line_no, row in enumerate(reader, start=2):
        yield source_name, line_no, {key: (row.get(column) or "").strip() for key, column in columns.items()}


def input_streams(paths: list[Path]) -> Iterator[tuple[str, TextIO]]:
    for path in paths:
        if path.is_dir():
            nested = sorted(p for p in path.rglob("*") if p.suffix.lower() in {".csv", ".zip"})
            yield from input_streams(nested)
        elif path.suffix.lower() == ".csv":
            handle = path.open("r", encoding="utf-8-sig", newline="")
            try:
                yield str(path), handle
            finally:
                handle.close()
        elif path.suffix.lower() == ".zip":
            with zipfile.ZipFile(path) as archive:
                for name in sorted(n for n in archive.namelist() if n.lower().endswith(".csv") and not n.startswith("__MACOSX/")):
                    with archive.open(name) as binary:
                        text = io.TextIOWrapper(binary, encoding="utf-8-sig", newline="")
                        # The TextIOWrapper owns the member stream; detach so the ZipExtFile
                        # remains under the archive context manager's control.
                        yield f"{path.name}:{name}", text
                        try:
                            text.detach()
                        except Exception:
                            pass
        else:
            raise ValueError(f"Unsupported input type: {path} (expected CSV, ZIP, or a directory)")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inputs", nargs="+", type=Path, help="CSV files, ZIP files, or directories containing them")
    parser.add_argument("--output-dir", type=Path, default=Path("data/historical"))
    parser.add_argument("--timezone", default="America/Toronto", help="Timezone used for calendar features")
    parser.add_argument("--min-duration-seconds", type=float, default=30.0)
    args = parser.parse_args()

    timezone = ZoneInfo(args.timezone)
    network: dict[dt.datetime, list[int]] = defaultdict(lambda: [0, 0])
    station: dict[tuple[str, dt.datetime], list[int]] = defaultdict(lambda: [0, 0])
    seen_trip_ids: set[str] = set()
    stats = {"files": 0, "rows_read": 0, "accepted_trips": 0, "duplicate_trip_ids": 0,
             "invalid_rows": 0, "short_trips": 0, "missing_station_or_time": 0}
    min_hour: dt.datetime | None = None
    max_hour: dt.datetime | None = None

    for source_name, stream in input_streams(args.inputs):
        stats["files"] += 1
        try:
            for filename, line_no, row in iter_csv_stream(stream, source_name):
                stats["rows_read"] += 1
                trip_id = row.get("trip_id", "")
                if trip_id:
                    if trip_id in seen_trip_ids:
                        stats["duplicate_trip_ids"] += 1
                        continue
                    seen_trip_ids.add(trip_id)
                start_id = normalize_station_id(row.get("start_station", ""))
                end_id = normalize_station_id(row.get("end_station", ""))
                start_time = parse_timestamp(row.get("start_time", ""), timezone)
                end_time = parse_timestamp(row.get("end_time", ""), timezone)
                if not start_id or not end_id or start_time is None or end_time is None:
                    stats["missing_station_or_time"] += 1
                    continue
                if end_time < start_time:
                    stats["invalid_rows"] += 1
                    continue
                duration = None
                if row.get("duration"):
                    try:
                        duration = float(row["duration"])
                    except ValueError:
                        stats["invalid_rows"] += 1
                        continue
                if duration is not None and duration < args.min_duration_seconds:
                    stats["short_trips"] += 1
                    continue
                start_hour = start_time.replace(minute=0, second=0, microsecond=0)
                end_hour = end_time.replace(minute=0, second=0, microsecond=0)
                network[start_hour][0] += 1
                station[(start_id, start_hour)][0] += 1
                network[end_hour][1] += 1
                station[(end_id, end_hour)][1] += 1
                min_hour = start_hour if min_hour is None else min(min_hour, start_hour, end_hour)
                max_hour = end_hour if max_hour is None else max(max_hour, start_hour, end_hour)
                stats["accepted_trips"] += 1
        except ValueError as exc:
            print(f"ERROR: {source_name}: {exc}", file=sys.stderr)
            return 2

    if not stats["accepted_trips"] or min_hour is None or max_hour is None:
        print("No valid trips were imported. Check the CSV headers and timestamps.", file=sys.stderr)
        return 2

    hours: list[dt.datetime] = []
    cursor = min_hour
    while cursor <= max_hour:
        hours.append(cursor)
        cursor += dt.timedelta(hours=1)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    hourly_path = args.output_dir / "hourly_network.csv"
    with hourly_path.open("w", encoding="utf-8", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(["hour_local", "departures", "arrivals", "net_change_bikes"])
        for hour in hours:
            departures, arrivals = network.get(hour, [0, 0])
            writer.writerow([hour.isoformat(sep=" "), departures, arrivals, arrivals - departures])

    station_ids = sorted({station_id for station_id, _ in station})
    station_path = args.output_dir / "station_hourly.csv"
    with station_path.open("w", encoding="utf-8", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(["hour_local", "station_id", "departures", "arrivals", "net_change_bikes"])
        for (station_id, hour), (departures, arrivals) in sorted(station.items(), key=lambda item: (item[0][1], item[0][0])):
            writer.writerow([hour.isoformat(sep=" "), station_id, departures, arrivals, arrivals - departures])

    week_observations: dict[int, int] = defaultdict(int)
    network_by_week_hour: dict[int, list[int]] = defaultdict(lambda: [0, 0])
    station_by_week_hour: dict[tuple[str, int], list[int]] = defaultdict(lambda: [0, 0])
    for hour in hours:
        how = hour.weekday() * 24 + hour.hour
        week_observations[how] += 1
        dep, arr = network.get(hour, [0, 0])
        network_by_week_hour[how][0] += dep
        network_by_week_hour[how][1] += arr
    for (station_id, hour), (dep, arr) in station.items():
        how = hour.weekday() * 24 + hour.hour
        station_by_week_hour[(station_id, how)][0] += dep
        station_by_week_hour[(station_id, how)][1] += arr

    station_profiles = []
    for station_id in station_ids:
        for how in range(168):
            dep, arr = station_by_week_hour.get((station_id, how), [0, 0])
            total_dep, total_arr = network_by_week_hour.get(how, [0, 0])
            observations = max(1, week_observations.get(how, 0))
            station_profiles.append({
                "station_id": station_id,
                "hour_of_week": how,
                "average_departures": dep / observations,
                "average_arrivals": arr / observations,
                "departure_share": dep / total_dep if total_dep > 0 else 0.0,
                "arrival_share": arr / total_arr if total_arr > 0 else 0.0,
                "observed_hour_bins": week_observations.get(how, 0),
            })

    profile_path = args.output_dir / "station_profiles.json"
    profile_path.write_text(json.dumps({
        "timezone": args.timezone,
        "station_count": len(station_ids),
        "hour_of_week_definition": "Monday=0; hour 0..23",
        "profiles": station_profiles,
    }, indent=2), encoding="utf-8")

    metadata = {
        "source": "City of Toronto Bike Share Toronto Ridership Data (user-supplied CSV/ZIP resources)",
        "license": "Open Government Licence - Toronto",
        "timezone": args.timezone,
        "timestamp_assumption": "Naive source timestamps are interpreted as Toronto local wall time; timezone-aware values are converted to Toronto local time.",
        "generated_at_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "time_start_local": min_hour.isoformat(sep=" "),
        "time_end_local": max_hour.isoformat(sep=" "),
        "hour_bins": len(hours),
        "station_count": len(station_ids),
        "minimum_trip_duration_seconds": args.min_duration_seconds,
        "statistics": stats,
        "outputs": [hourly_path.name, station_path.name, profile_path.name],
    }
    (args.output_dir / "import_report.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    print(json.dumps(metadata, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

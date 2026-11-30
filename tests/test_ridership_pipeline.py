#!/usr/bin/env python3
"""Offline contract test for Toronto trip import, model training and exported-tree parity."""
from __future__ import annotations
import csv
import json
import math
import pathlib
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def eval_tree(tree: dict, features: list[float]) -> float:
    node = 0
    while tree["feature"][node] >= 0:
        feature = tree["feature"][node]
        node = tree["left"][node] if features[feature] <= tree["threshold"][node] else tree["right"][node]
    return float(tree["value"][node])


def eval_model(model: dict, kind: str, features: list[float]) -> float:
    base = float(model[f"base_{kind}"])
    lr = float(model["learning_rate"])
    return max(0.0, base + lr * sum(eval_tree(t, features) for t in model[f"trees_{kind}"]))


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="bike-station-ridership-") as tmp:
        tmp_path = pathlib.Path(tmp)
        csv_path = tmp_path / "trips.csv"
        # Six hundred continuous hours provide >168 lag hours and a chronological holdout.
        with csv_path.open("w", newline="", encoding="utf-8") as fh:
            writer = csv.writer(fh)
            writer.writerow(["Trip Id", "Trip Duration", "Start Station Id", "Start Time", "End Station Id", "End Time"])
            trip_id = 1
            start = __import__("datetime").datetime(2024, 4, 1)
            for hour_index in range(600):
                hour = start + __import__("datetime").timedelta(hours=hour_index)
                # Deterministic weekday/hour shape, deliberately non-constant for model testing.
                dep_count = 1 + (hour.hour // 5) + (2 if hour.weekday() < 5 and 7 <= hour.hour <= 9 else 0)
                arr_count = 1 + ((hour.hour + 3) // 6) + (2 if hour.weekday() < 5 and 16 <= hour.hour <= 19 else 0)
                for n in range(dep_count):
                    station = f"DEMO-{1 + ((n + hour_index) % 12):03d}"
                    destination = f"DEMO-{1 + ((n + hour_index + 1) % 12):03d}"
                    t0 = hour.replace(minute=5 + n)
                    t1 = hour.replace(minute=35 + n)
                    writer.writerow([trip_id, 1800, station, t0.isoformat(sep=" "), destination, t1.isoformat(sep=" ")])
                    trip_id += 1
                for n in range(arr_count):
                    station = f"DEMO-{1 + ((n + hour_index + 2) % 12):03d}"
                    destination = f"DEMO-{1 + ((n + hour_index + 3) % 12):03d}"
                    t0 = hour.replace(minute=10 + n)
                    t1 = hour.replace(minute=45 + n)
                    writer.writerow([trip_id, 2100, station, t0.isoformat(sep=" "), destination, t1.isoformat(sep=" ")])
                    trip_id += 1
            # duplicate, too-short, invalid, and missing records exercise importer rejection.
            writer.writerow([1, 1800, "DEMO-001", "2024-04-01 00:05:00", "DEMO-002", "2024-04-01 00:35:00"])
            writer.writerow([trip_id, 5, "DEMO-001", "2024-04-01 00:05:00", "DEMO-002", "2024-04-01 00:05:05"]); trip_id += 1
            writer.writerow([trip_id, 1800, "DEMO-001", "not-a-time", "DEMO-002", "2024-04-01 01:00:00"])

        # Exercise ZIP input (same delivery form used for Toronto open-data resources).
        zip_path = tmp_path / "trips.zip"
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.write(csv_path, arcname="monthly/trips.csv")
        imported = tmp_path / "historical"
        subprocess.run([sys.executable, str(ROOT / "scripts/import_ridership.py"), str(zip_path), "--output-dir", str(imported)], check=True, cwd=ROOT, capture_output=True, text=True)
        report = json.loads((imported / "import_report.json").read_text())
        check(report["statistics"]["accepted_trips"] > 3500, f"trip rows were not imported: {report['statistics']}")
        check(report["statistics"]["duplicate_trip_ids"] == 1, "duplicate trip ID was not rejected")
        check(report["statistics"]["short_trips"] == 1, "short trip was not rejected")
        check(report["statistics"]["missing_station_or_time"] >= 1, "invalid timestamp was not rejected")
        hourly = list(csv.DictReader((imported / "hourly_network.csv").open()))
        check(len(hourly) == 600, f"hourly series is not continuous: expected 600 rows, got {len(hourly)}")
        check(all(int(row["departures"]) >= 0 and int(row["arrivals"]) >= 0 for row in hourly), "negative trip aggregate")
        profiles = json.loads((imported / "station_profiles.json").read_text())
        check(profiles["station_count"] == 12, "station-hour profiles missing stations")
        check(len(profiles["profiles"]) == 12 * 168, "station-hour profile grid must contain 168 bins per station")

        model_path = tmp_path / "demand_model.json"
        report_path = tmp_path / "training_report.json"
        # Add an extreme, holdout-only station to ensure station share profiles
        # are derived strictly from the training period and do not leak test data.
        with (imported / "station_hourly.csv").open("a", newline="", encoding="utf-8") as fh:
            writer = csv.writer(fh)
            holdout_hour = start + __import__("datetime").timedelta(hours=599)
            writer.writerow([holdout_hour.isoformat(sep=" "), "HOLDOUT-ONLY", 100000, 100000, 0])
        subprocess.run([
            sys.executable, str(ROOT / "scripts/train_demand_model.py"),
            "--hourly", str(imported / "hourly_network.csv"),
            "--station-profiles", str(imported / "station_profiles.json"),
            "--station-hourly", str(imported / "station_hourly.csv"),
            "--model-output", str(model_path), "--report-output", str(report_path),
            "--estimators", "30",
        ], check=True, cwd=ROOT, capture_output=True, text=True)
        model = json.loads(model_path.read_text())
        training_report = json.loads(report_path.read_text())
        check(model["schema_version"] == 2, "model schema version does not enforce training-only station profiles")
        check(model["model_type"] == "gradient_boosting_regressor", "unexpected model type")
        check(model["train_rows"] >= 100 and model["test_rows"] >= 30, "training/holdout split too small")
        check(len(model["station_profiles"]) == 12 * 168, "trained artifact omitted station profiles or included holdout-only stations")
        check(model["station_profiles_training_only"] is True, "station profiles are not marked training-only")
        check(model["station_profile_training_end_local"] < model["test_start_local"], "station profile training period overlaps the chronological holdout")
        check(training_report["station_profile_training_only"] is True, "training report does not document leakage prevention")
        check(training_report["station_profile_station_count"] == 12, "holdout-only station leaked into model station profiles")
        check(training_report["validation_method"].startswith("Chronological"), "model validation is not chronological")
        check("baseline_departures" in training_report["metrics"] and "baseline_arrivals" in training_report["metrics"], "baseline comparison metrics absent")
        check(isinstance(model["beats_baseline_departures"], bool) and isinstance(model["beats_baseline_arrivals"], bool), "baseline comparison flags missing")
        check("departures" in training_report["metrics"] and "arrivals" in training_report["metrics"], "forecast metrics absent")
        check(all(math.isfinite(float(v)) and float(v) >= 0 for v in [
            training_report["metrics"]["departures"]["mae"],
            training_report["metrics"]["departures"]["rmse"],
            training_report["metrics"]["arrivals"]["mae"],
            training_report["metrics"]["arrivals"]["rmse"],
        ]), "forecast error metrics invalid")
        # Validate exported tree arrays structurally and evaluate a real holdout feature vector.
        for kind in ("departures", "arrivals"):
            trees = model[f"trees_{kind}"]
            check(len(trees) == 30, f"expected 30 exported {kind} trees")
            for tree in trees:
                lengths = {len(tree[key]) for key in ("left", "right", "feature", "threshold", "value")}
                check(len(lengths) == 1 and next(iter(lengths)) > 0, f"malformed {kind} tree")
                check(all((f < 0) or f < len(model["feature_names"]) for f in tree["feature"]), f"invalid {kind} tree feature index")
        check(eval_model(model, "departures", [8, 1, 4, 10, 9, 11, 10, 8, 7]) >= 0, "exported model inference failed")
        for sample in model.get("holdout_samples", []):
            for kind in ("departures", "arrivals"):
                expected = float(sample[f"predicted_{kind}"])
                exported = eval_model(model, kind, sample["features"])
                check(abs(exported - expected) < 1e-5, f"exported {kind} tree prediction differs from scikit-learn holdout prediction")
        # Retain an explicitly synthetic model only for the C++ runtime contract test.
        # It is written under .run (gitignored) and is never a production/trained Toronto model.
        test_model_path = ROOT / ".run" / "phase4-test-demand-model.json"
        test_model_path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(model_path, test_model_path)

    print("Ridership pipeline validation passed: ZIP import, header aliases, row filtering, hourly continuity, station profiles, chronological GBRT training, metrics and exported tree parity.")
    print(f"Synthetic runtime test model: {test_model_path}")


if __name__ == "__main__":
    main()

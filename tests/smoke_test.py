#!/usr/bin/env python3
"""End-to-end smoke test. Start services with scripts/start-local.sh first."""
import json
import os
import pathlib
import time
import urllib.error
import urllib.request

BASE = "http://127.0.0.1:8787"
CHECKS_PASSED = 0

def get(path):
    with urllib.request.urlopen(BASE + path, timeout=3) as response:
        return json.loads(response.read().decode("utf-8"))

def post(path, payload):
    data = json.dumps(payload).encode("utf-8")
    request = urllib.request.Request(BASE + path, data=data, headers={"Content-Type":"application/json"}, method="POST")
    with urllib.request.urlopen(request, timeout=3) as response:
        return json.loads(response.read().decode("utf-8"))

def post_expect_error(path, payload, expected_status=400):
    data = json.dumps(payload).encode("utf-8")
    request = urllib.request.Request(BASE + path, data=data, headers={"Content-Type":"application/json"}, method="POST")
    try:
        urllib.request.urlopen(request, timeout=3)
    except urllib.error.HTTPError as error:
        return error.code == expected_status
    return False

def raw_post_expect_status(path, data, expected_status):
    request = urllib.request.Request(BASE + path, data=data, headers={"Content-Type":"application/json"}, method="POST")
    try:
        with urllib.request.urlopen(request, timeout=5) as response:
            return response.status == expected_status
    except urllib.error.HTTPError as error:
        return error.code == expected_status

def check(condition, message):
    global CHECKS_PASSED
    if not condition:
        raise AssertionError(message)
    CHECKS_PASSED += 1
    print(f"PASS: {message}")

def wait_for_command(result, timeout=3.0, expect_rejected=False):
    if not result.get("ok") or not result.get("accepted"):
        raise AssertionError(result.get("error") or result.get("message") or "Command was not accepted")
    command_id = int(result["command_id"])
    deadline = time.time() + timeout
    latest = None
    while time.time() < deadline:
        time.sleep(0.05)
        latest = get("/api/v1/simulator")
        if int(latest.get("last_command_id", 0)) >= command_id:
            if int(latest.get("last_command_id", 0)) == command_id and latest.get("last_command_status") == "rejected" and not expect_rejected:
                raise AssertionError(latest.get("last_command_message", "Controller rejected command"))
            return latest
    raise AssertionError(f"Controller did not acknowledge command {command_id}; last state={latest}")

health = get("/api/v1/health")
check(health.get("ok") is True, "health endpoint is responsive")
simulator_before_ping = get("/api/v1/simulator")
ping = post("/api/v1/simulator/commands", {"action":"ping"})
check(ping.get("ok") is True and ping.get("ready") is True and "command_id" not in ping, "simulator IPC readiness probe responds without mutating controller state")
with urllib.request.urlopen(BASE + "/api/v1/health", timeout=3) as response:
    check("Access-Control-Allow-Origin" not in response.headers, "same-origin API does not expose wildcard CORS")
check(raw_post_expect_status("/api/v1/recommendation-decisions", b"{" + b" " * (300 * 1024) + b"}", 413), "HTTP API rejects request bodies above the configured size limit")
with urllib.request.urlopen(BASE + "/", timeout=3) as response:
    check(response.status == 200 and "Network Overview" in response.read().decode("utf-8"), "dashboard shell is served successfully")
network = get("/api/v1/network")
check(len(network.get("stations", [])) >= 8, "network snapshot contains station records")
check(network.get("source") in ("demo_synthetic", "gbfs_live"), "network source is explicitly identified")
analytics = get("/api/v1/analytics")
check(len(analytics.get("stations", [])) > 0, "analytics engine publishes station calculations")
check(isinstance(analytics.get("recommendations"), list), "analytics response contains recommendation collection")
check(isinstance(analytics.get("forecast_model"), dict), "analytics publishes historical forecast model status")
recommendation_decisions = get("/api/v1/recommendation-decisions")
saved_scenarios = get("/api/v1/scenarios")
check(isinstance(recommendation_decisions, list), "operator decision history endpoint returns a list")
check(isinstance(saved_scenarios, list), "saved scenario endpoint returns a list")
if analytics.get("recommendations"):
    first_recommendation = analytics["recommendations"][0]
    decision_id = first_recommendation.get("recommendation_id")
    check(bool(decision_id), "optimizer provides stable recommendation identifiers")
    decision_result = post("/api/v1/recommendation-decisions", {"recommendation_id": decision_id, "decision": "reviewed", "note": "Smoke-test review"})
    check(decision_result.get("ok") is True, "operator can persist a recommendation review decision")
    refreshed_decisions = get("/api/v1/recommendation-decisions")
    check(any(item.get("recommendation_id") == decision_id and item.get("decision") == "reviewed" for item in refreshed_decisions), "operator decision is retrievable from persistent history")
    check(post_expect_error("/api/v1/recommendation-decisions", {"recommendation_id": decision_id, "decision": "auto_dispatch"}), "unsupported operator decision is rejected")
    check(post_expect_error("/api/v1/recommendation-decisions", {"recommendation_id": decision_id, "decision": "reviewed", "note": "x" * 241}), "oversized operator decision note is rejected")
    check(post_expect_error("/api/v1/recommendation-decisions", {"recommendation_id": "stale-or-invented-recommendation", "decision": "accepted"}), "stale or fabricated recommendation IDs cannot be recorded")
if __import__("os").environ.get("BS_EXPECT_TRAINED_MODEL") == "1":
    model_info = analytics["forecast_model"]
    check(model_info.get("loaded") is True and model_info.get("status") == "trained", "C++ analytics runtime loads the exported gradient-boosted model")
    forecasted = [s for s in analytics["stations"] if s.get("forecast_available")]
    check(len(forecasted) >= 8, "C++ runtime allocates model forecasts to station-hour profiles")
    check(all(0 <= s["forecast_empty_probability"] <= 1 and 0 <= s["forecast_full_probability"] <= 1 for s in forecasted), "station forecast probabilities are bounded")
    check(model_info.get("test_rows", 0) >= 30 and model_info.get("mae_departures") is not None, "model validation metadata is exposed to the operations UI")
simulator = get("/api/v1/simulator")
check(len(simulator.get("ports", [])) >= 20, "simulator publishes a virtual dock grid")
check("controller" in simulator, "simulator publishes controller timing telemetry")
check(simulator["controller"].get("scheduler_policy") == "host_default" and simulator["controller"].get("scheduler_applied") is False, "host build does not misreport QNX real-time scheduling")
baseline_reset = post("/api/v1/simulator/commands", {"action":"reset"})
wait_for_command(baseline_reset)

station_id = "DEMO-009" if any(s["station_id"] == "DEMO-009" for s in network["stations"]) else network["stations"][0]["station_id"]
result = post("/api/v1/scenarios", {"action":"run_signature_scenario", "station_id":station_id, "demand_multiplier":3.0, "fault_rate_percent":20})
check(result.get("ok") is True and result.get("accepted") is True, "integrated predictive-fault scenario command is queued")
latest = wait_for_command(result)
check(latest.get("scenario_active") is True, "integrated scenario is active")
check(int(latest.get("faulted_ports", 0)) > 0, "virtual dock fault is isolated")

analytics = None
for _ in range(15):
    time.sleep(0.3)
    analytics = get("/api/v1/analytics")
    if analytics.get("integrated_scenario", {}).get("active") is True:
        break
integrated = analytics.get("integrated_scenario", {})
check(integrated.get("active") is True, "analytics engine receives the virtual infrastructure overlay")
check(integrated.get("demand_multiplier") == 3.0, "scenario demand multiplier is published to analytics")
check(integrated.get("risk_before") == "none" and integrated.get("risk_after") == "watch_depletion", "scenario pressure and virtual faults change the target risk from normal to watch")
check(integrated.get("blocked_bikes") == 3 and integrated.get("blocked_docks") == 1, "signature scenario isolates both occupied-bike and empty-return-dock ports")
check(integrated.get("effective_available_bikes") == 6 and integrated.get("observed_available_bikes") == 9, "simulated bike faults reduce effective rental inventory without mutating observed inventory")
check(integrated.get("effective_available_docks") == 9 and integrated.get("observed_available_docks") == 10, "simulated dock faults reduce effective return capacity without mutating observed inventory")
check(integrated.get("bike_risk_before") == "none" and integrated.get("bike_risk_after") == "watch_depletion", "integrated scenario recalculates bike depletion risk independently")
check(integrated.get("dock_risk_before") is not None and integrated.get("dock_risk_after") is not None, "integrated scenario exposes independent return-capacity risk before and after")
target_calc = next(s for s in analytics["stations"] if s["station_id"] == station_id)
check(target_calc.get("scenario_adjusted") is True and target_calc.get("observed_bike_velocity_per_min") == -0.05, "scenario-adjusted forecast retains its observed baseline velocity")
check(any(r.get("recipient_station_id") == station_id for r in analytics["recommendations"]), "rebalancing optimizer recalculates a recommendation for the scenario target")

# Persist the integrated scenario with its observed baseline provenance. Reloading it
# reconfigures/reruns the virtual scenario; it is not a bit-exact controller memory restore.
scenario_name = f"Smoke integrated scenario {int(time.time())}"
saved_result = post("/api/v1/scenarios/save", {"name": scenario_name})
check(saved_result.get("ok") is True and saved_result.get("source") == "simulation_synthetic", "integrated virtual scenario is saved as explicitly synthetic")
check(saved_result.get("observed_network_source") == network.get("source"), "saved scenario records the observed network source separately")
check(saved_result.get("observed_snapshot_timestamp") is not None, "saved scenario captures the source snapshot timestamp")
check(post_expect_error("/api/v1/scenarios/save", {"name": "   "}), "blank saved scenario names are rejected")
check(post_expect_error("/api/v1/scenarios/load", {"scenario_id": "scenario-does-not-exist"}), "unknown saved scenario IDs are rejected")
saved_list = get("/api/v1/scenarios")
saved_record = next((item for item in saved_list if item.get("scenario_id") == saved_result.get("scenario_id")), None)
check(saved_record is not None and saved_record.get("restore_mode") == "reconfigure_and_rerun", "saved scenario library exposes the explicit restore mode")
state_dir = pathlib.Path(os.environ.get("BS_STATE_DIR", ".run/state"))
scenario_log = state_dir / "saved_scenarios.jsonl"
check(scenario_log.exists() and saved_result.get("scenario_id") in scenario_log.read_text(encoding="utf-8"), "saved scenario is persisted in the append-only state archive")

# Separate return-capacity scenario: a station near dock saturation should cross into critical
# saturation when the scenario removes additional virtual return ports.
saturation_scenario = post("/api/v1/scenarios", {"action":"run_signature_scenario", "station_id":"DEMO-004", "base_dock_count":28, "demand_multiplier":3.0, "fault_rate_percent":50})
saturation_sim = wait_for_command(saturation_scenario)
check(saturation_sim.get("scenario_active") is True and saturation_sim.get("blocked_docks", 0) >= 2, "return-capacity scenario injects virtual faults into empty docks")
saturation_analytics = {}
for _ in range(20):
    time.sleep(0.15)
    saturation_analytics = get("/api/v1/analytics").get("integrated_scenario", {})
    if saturation_analytics.get("target_station_id") == "DEMO-004" and saturation_analytics.get("dock_risk_after") == "critical_saturation":
        break
check(saturation_analytics.get("dock_risk_before") == "watch_saturation" and saturation_analytics.get("dock_risk_after") == "critical_saturation", "integrated scenario escalates an independently calculated return-saturation risk")
check(saturation_analytics.get("bike_risk_after") == "none", "return-saturation scenario does not misclassify bike depletion")
latest_analytics = get("/api/v1/analytics")
overflow_recommendations = [r for r in latest_analytics.get("recommendations", []) if r.get("recommendation_type") == "saturation_overflow" and r.get("donor_station_id") == "DEMO-004"]
check(bool(overflow_recommendations), "optimizer recommends moving bikes away from a saturated source to a station with spare return docks")
if overflow_recommendations:
    overflow = overflow_recommendations[0]
    check(0 < overflow.get("bikes_to_move", 0) <= overflow.get("vehicle_capacity", 0), "saturation overflow transfer respects vehicle capacity")
    check(overflow.get("recipient_station_id") != "DEMO-004", "saturation overflow chooses a distinct recipient")
    check(overflow.get("urgency") in {"watch", "critical"}, "saturation overflow urgency reflects the saturated source rather than the safe recipient")
    check(str(overflow.get("source_risk", "")).endswith("_saturation"), "saturation overflow exposes saturation-specific source risk")

reset = post("/api/v1/simulator/commands", {"action":"reset"})
check(reset.get("ok") is True, "simulator reset command is accepted")
wait_for_command(reset)

configured = post("/api/v1/simulator/commands", {"action":"configure", "base_dock_count":26, "additional_docks":2, "charger_ratio":1.0, "demand_multiplier":3.0, "power_cap_kw":0.5, "fault_rate_percent":0, "ambient_temp_c":60})
check(configured.get("ok") is True, "capacity and charging configuration is accepted")
sim = wait_for_command(configured)
time.sleep(0.25)
sim = get("/api/v1/simulator")
check(len(sim.get("ports", [])) == 28 and sim.get("base_dock_count") == 26, "capacity configuration uses the selected station's base capacity plus additions")
check(sim.get("power_requested_kw", 0) > sim.get("power_cap_kw", 0), "charging simulator detects power demand above the configured cap")
check(sim.get("throttled_ports", 0) > 0, "charging simulator throttles virtual ports under power constraints")
check(sim.get("power_throttling_events", 0) > 0, "charging simulator counts cumulative transitions into throttled state")
check(sim.get("average_ebike_charge_readiness_percent") is not None and 0 <= sim.get("average_ebike_charge_readiness_percent") <= 100, "simulator publishes a bounded e-bike charge readiness measure")
check(0 <= sim.get("effective_uptime_percent") <= 100, "simulator publishes bounded effective uptime")
check(sim.get("power_delivered_kw", 0) <= sim.get("power_cap_kw", 0) + 0.01, "simulated delivered charging power remains within the configured cap")

# Fault every currently occupied port to force an unfulfilled rental, then fault every empty
# port to force a blocked return. These are virtual events and must update separate counters.
for port in range(1, 14):
    fault_result = post("/api/v1/simulator/commands", {"action":"inject_fault", "port_id":port, "fault":"test_unavailable"})
    wait_for_command(fault_result)
rental_miss = post("/api/v1/simulator/commands", {"action":"simulate_rental_request"})
rental_miss_state = wait_for_command(rental_miss)
check(rental_miss_state.get("unfulfilled_bike_requests") == 1, "simulator records an unfulfilled rental when no rentable virtual bike remains")
for port in range(14, 29):
    fault_result = post("/api/v1/simulator/commands", {"action":"inject_fault", "port_id":port, "fault":"test_unavailable"})
    wait_for_command(fault_result)
blocked_return = post("/api/v1/simulator/commands", {"action":"simulate_dock_return"})
blocked_return_state = wait_for_command(blocked_return)
check(blocked_return_state.get("blocked_dock_returns") == 1, "simulator records a blocked return when no EMPTY_READY virtual dock remains")
check(blocked_return_state.get("blocked_bikes") >= 7 and blocked_return_state.get("blocked_docks") >= 7, "fault accounting separates bike capacity from return-dock capacity")

reset_before_transition = post("/api/v1/simulator/commands", {"action":"reset"})
wait_for_command(reset_before_transition)

arrival = post("/api/v1/simulator/commands", {"action":"simulate_arrival", "port_id":20})
arrival_state = wait_for_command(arrival)
check(arrival.get("ok") is True, "simulated bike return is accepted by an empty port")
arrival_port = next(p for p in arrival_state["ports"] if p["port_id"] == 20)
check(arrival_port.get("state") in ("CHARGING_ACTIVE", "CHARGING_THROTTLED", "OCCUPIED_LOCKED"), "bike return transitions the port into an occupied state")
release = post("/api/v1/simulator/commands", {"action":"request_release", "port_id":20})
release_state = wait_for_command(release)
check(release.get("ok") is True, "release request is accepted for an occupied port")
release_port = next(p for p in release_state["ports"] if p["port_id"] == 20)
check(release_port.get("state") == "RELEASE_PENDING", "release request transitions the port into RELEASE_PENDING")

reset = post("/api/v1/simulator/commands", {"action":"reset"})
check(reset.get("ok") is True, "simulator reset command is accepted after extended tests")
wait_for_command(reset)
invalid_release = post("/api/v1/simulator/commands", {"action":"request_release", "port_id":20})
invalid_state = wait_for_command(invalid_release, expect_rejected=True)
check(invalid_state.get("last_command_status") == "rejected", "controller rejects an invalid release from an empty port")

loaded_result = post("/api/v1/scenarios/load", {"scenario_id": saved_result["scenario_id"]})
check(loaded_result.get("ok") is True and loaded_result.get("simulator_command", {}).get("accepted") is True, "saved scenario load queues a simulator reconfiguration")
loaded_state = wait_for_command(loaded_result["simulator_command"])
check(loaded_state.get("scenario_active") is True and loaded_state.get("target_station_id") == station_id, "saved integrated scenario is re-run with its original target station")
check(loaded_state.get("demand_multiplier") == 3.0 and loaded_state.get("fault_rate_percent") == 20, "saved scenario restores its configuration values")
reset_after_restore = post("/api/v1/simulator/commands", {"action":"reset"})
wait_for_command(reset_after_restore)
print(f"\nAll Bike Station smoke tests passed ({CHECKS_PASSED} assertions).")

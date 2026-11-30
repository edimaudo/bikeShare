#!/usr/bin/env python3
"""Browser-level UX regression checks for a running local Bike Station instance.

Requires Playwright's Python package and Chromium. Run scripts/start-local.sh first.
"""
from __future__ import annotations

import json
import os
import pathlib
import re
import urllib.request
from playwright.sync_api import sync_playwright

ROOT = pathlib.Path(__file__).resolve().parents[1]
BASE = f"http://127.0.0.1:{os.environ.get('BS_HTTP_PORT', '8787')}"


def get_json(path: str) -> dict:
    with urllib.request.urlopen(BASE + path, timeout=4) as response:
        return json.loads(response.read().decode("utf-8"))


def main() -> None:
    (ROOT / "validation").mkdir(parents=True, exist_ok=True)
    fixtures = {
        "network": get_json("/api/v1/network"),
        "analytics": get_json("/api/v1/analytics"),
        "simulator": get_json("/api/v1/simulator"),
        "decisions": [],
        "scenarios": [],
    }
    # Exercise the signature scenario view with an explicitly synthetic overlay.
    fixtures["simulator"].update({
        "scenario_active": True, "target_station_id": "DEMO-009", "blocked_bikes": 3,
        "blocked_docks": 1, "unfulfilled_bike_requests": 2, "blocked_dock_returns": 1,
        "average_ebike_charge_readiness_percent": 75.0, "electric_bikes_ready": 3,
        "electric_bikes_in_service": 4, "power_throttling_events": 5, "power_delivered_kw": 2.0,
        "throttled_ports": 2, "power_requested_kw": 3.0, "power_cap_kw": 2.0,
        "effective_uptime_percent": 95.0, "faulted_ports": 4, "dock_count": 20,
    })
    fixtures["analytics"]["integrated_scenario"] = {
        "active": True, "target_station_id": "DEMO-009", "blocked_bikes": 3,
        "blocked_docks": 1, "demand_multiplier": 3.0,
        "effective_bike_velocity_per_min": -0.15, "effective_dock_velocity_per_min": -0.06,
        "observed_available_bikes": 9, "effective_available_bikes": 6,
        "observed_available_docks": 10, "effective_available_docks": 9,
        "risk_before": "none", "risk_after": "watch_depletion",
        "bike_risk_before": "none", "bike_risk_after": "watch_depletion",
        "dock_risk_before": "none", "dock_risk_after": "none",
        "recommendation_recalculated": True,
    }
    html = (ROOT / "frontend/index.html").read_text(encoding="utf-8")
    css = (ROOT / "frontend/css/app.css").read_text(encoding="utf-8")
    js = (ROOT / "frontend/js/app.js").read_text(encoding="utf-8")
    # Use the actual local API response and local assets. Avoid external font, tile and CDN requests.
    html = re.sub(r'<link[^>]+fonts\.googleapis[^>]*>', "", html)
    html = re.sub(r'<link[^>]+fonts\.gstatic[^>]*>', "", html)
    html = re.sub(r'<link[^>]+leaflet[^>]*>', "", html)
    html = html.replace('<link rel="stylesheet" href="/css/app.css">', f"<style>{css}</style>")
    html = re.sub(r'<script src="[^"]*leaflet[^"]*"[^>]*></script>', "", html)
    html = html.replace('<script src="/js/app.js"></script>', "")
    fixture_js = json.dumps(fixtures, separators=(",", ":"))
    mock = f'''<script>
const __fixtures = {fixture_js};
const __json = (value, status=200) => new Response(JSON.stringify(value), {{status, headers:{{'Content-Type':'application/json'}}}});
window.fetch = async (url, options={{}}) => {{
 const path = String(url).split('?')[0];
 const method = String(options.method || 'GET').toUpperCase();
 const body = options.body ? JSON.parse(options.body) : {{}};
 if (path.endsWith('/recommendation-decisions') && method === 'GET') return __json(__fixtures.decisions);
 if (path.endsWith('/recommendation-decisions') && method === 'POST') {{
   const record = {{...body, created_at:new Date().toISOString(), source:'operator_review'}};
   __fixtures.decisions.push(record);
   return __json({{...record, ok:true}}, 201);
 }}
 if (path.endsWith('/scenarios') && method === 'GET') return __json(__fixtures.scenarios);
 if (path.endsWith('/scenarios/save') && method === 'POST') {{
   const sim = __fixtures.simulator;
   const record = {{scenario_id:'scenario-ux-'+Date.now(), name:body.name, created_at:new Date().toISOString(), source:'simulation_synthetic', scenario_active:Boolean(sim.scenario_active), target_station_id:sim.target_station_id || 'DEMO-009', target_station_name:'Demonstration Station', restore_mode:'reconfigure_and_rerun', base_dock_count:sim.base_dock_count || 20, additional_docks:sim.additional_docks || 0, charger_ratio:sim.charger_ratio ?? 0.35, power_cap_kw:sim.power_cap_kw || 2, demand_multiplier:sim.demand_multiplier || 1, fault_rate_percent:sim.fault_rate_percent || 0, ambient_temp_c:sim.ambient_temp_c || 28, dock_count:sim.dock_count || 20, faulted_ports:sim.faulted_ports || 0}};
   __fixtures.scenarios.push(record);
   return __json({{...record, ok:true}}, 201);
 }}
 if (path.endsWith('/scenarios/load') && method === 'POST') return __json({{ok:true, scenario_id:body.scenario_id, simulator_command:{{ok:true, accepted:true, command_id:0}}}});
 if (path.endsWith('/simulator/commands') && method === 'POST') return __json({{ok:true, accepted:true, command_id:0}});
 const data = path.endsWith('/network') ? __fixtures.network : path.endsWith('/analytics') ? __fixtures.analytics : path.endsWith('/simulator') ? __fixtures.simulator : {{}};
 return __json(data);
}};
</script><script>{js}</script>'''
    html = html.replace("</body>", mock + "</body>")

    errors: list[str] = []
    with sync_playwright() as playwright:
        launch_options = {"headless": True, "args": ["--no-sandbox", "--disable-dev-shm-usage"]}
        chromium_executable = os.environ.get("PLAYWRIGHT_CHROMIUM_EXECUTABLE")
        if chromium_executable:
            launch_options["executable_path"] = chromium_executable
        browser = playwright.chromium.launch(**launch_options)
        desktop = browser.new_page(viewport={"width": 1440, "height": 1000}, device_scale_factor=1)
        desktop.on("pageerror", lambda error: errors.append(str(error)))
        desktop.set_content(html, wait_until="domcontentloaded", timeout=15000)
        desktop.wait_for_timeout(800)
        assert desktop.locator("#kpi-stations").inner_text() != "—", "network KPI did not render"
        assert desktop.locator("#kpi-stale").inner_text() != "—", "stale data KPI did not render"
        desktop_columns = desktop.locator("#network-kpis").evaluate("element => getComputedStyle(element).gridTemplateColumns.split(' ').length")
        assert desktop_columns == 6, f"desktop KPI grid should use six columns, got {desktop_columns}"
        assert desktop.locator("#station-table-body tr").count() > 0, "station table did not render"
        assert int(desktop.locator("#availability-chart").get_attribute("data-points") or 0) > 0, "historical trend chart did not render real API series"
        desktop.screenshot(path=str(ROOT / "validation/phase2-overview.png"), full_page=True)
        desktop.locator('[data-range="1h"]').click()
        assert desktop.locator("#availability-chart").get_attribute("data-range") == "1h", "trend range control did not update chart"
        desktop.locator('[data-view="operations"]').click()
        assert desktop.locator("#view-operations").evaluate("element => element.classList.contains('active')"), "operations navigation failed"
        assert desktop.locator("#forecast-model-status").is_visible(), "forecast model status panel missing"
        if fixtures["analytics"].get("forecast_model", {}).get("loaded"):
            model_meta = desktop.locator("#forecast-model-meta").inner_text().lower()
            assert "holdout" in model_meta, "model validation metadata is not visible"
            assert "baseline" in model_meta, "weekday-hour baseline comparison is not visible"
            if not (fixtures["analytics"]["forecast_model"].get("beats_baseline_departures") and fixtures["analytics"]["forecast_model"].get("beats_baseline_arrivals")):
                assert desktop.locator("#forecast-model-status").evaluate("element => element.classList.contains('caution')"), "model that does not beat baseline is not presented with a caution state"
        if desktop.locator(".risk-row").count():
            desktop.locator(".risk-row").first.click()
            assert desktop.locator("#station-insight").get_by_text("15-minute net rate").count() == 1, "15-minute station metric missing"
            assert desktop.locator("#station-insight").get_by_text("30-minute net rate").count() == 1, "30-minute station metric missing"
            assert desktop.locator("#station-insight").get_by_text("Time at zero bikes (24h)").count() == 1, "empty duration metric missing"
            assert desktop.locator("#station-insight .station-forecast-panel").count() == 1, "station demand forecast or baseline explanation missing"
            if fixtures["analytics"].get("forecast_model", {}).get("loaded"):
                assert desktop.locator("#station-insight .forecast-stats").count() == 1, "trained station forecast values were not rendered"
                if not fixtures["analytics"].get("stations", [{}])[0].get("forecast_risk_eligible", False):
                    assert desktop.locator("#station-insight .forecast-tag").inner_text() in {"EXPLORATORY", "Exploratory"}, "unvalidated forecast is not labelled exploratory"
        desktop.screenshot(path=str(ROOT / "validation/phase2-operations.png"), full_page=True)
        desktop.locator('[data-view="simulator"]').click()
        assert desktop.locator("#port-grid .port-tile").count() > 0, "dock grid did not render"
        for selector in ("#sim-ports", "#sim-faults", "#sim-unfulfilled", "#sim-blocked-returns", "#sim-readiness", "#sim-throttle-events", "#sim-power", "#sim-uptime"):
            assert desktop.locator(selector).inner_text() != "—", f"simulator KPI missing: {selector}"
        assert desktop.locator("#simulate-rental-request").is_visible(), "simulated rental request action missing"
        assert desktop.locator("#simulate-dock-return-request").is_visible(), "simulated return request action missing"
        assert desktop.locator("#integrated-content").get_by_text("Bike risk after").count() == 1, "integrated bike-risk comparison missing"
        assert desktop.locator("#integrated-content").get_by_text("Return risk after").count() == 1, "integrated return-risk comparison missing"
        assert desktop.locator("#integrated-content").get_by_text("Scenario-effective return docks").count() == 1, "integrated return-capacity overlay missing"
        assert desktop.locator("#station-capacity-note").inner_text(), "selected station capacity explanation missing"
        first_port = desktop.locator("#port-grid .port-tile").first
        assert first_port.get_attribute("aria-label"), "virtual dock port has no accessible name"
        desktop.screenshot(path=str(ROOT / "validation/phase3-simulator.png"), full_page=True)
        desktop.locator('[data-view="operations"]').click()
        recommendation_text = desktop.locator("#recommendation-list").inner_text()
        if any(r.get("recommendation_type") == "saturation_overflow" for r in fixtures["analytics"].get("recommendations", [])):
            assert "Return-capacity overflow" in recommendation_text, "return-saturation optimization label missing"
            overflow_card = desktop.locator(".recommendation-card").filter(has_text="Return-capacity overflow").first
            assert overflow_card.locator(".risk-pill").inner_text().strip().lower() in {"watch", "critical"}, "overflow urgency pill should reflect saturated source risk"
        assert desktop.locator("#recommendation-list").inner_text(), "recommendation view is empty without an empty-state message"
        decision_button = desktop.locator("#recommendation-list button[data-decision]").first
        if decision_button.count():
            decision_id = decision_button.get_attribute("data-recommendation-id")
            decision_button.click()
            desktop.locator(".decision-history summary").click()
            desktop.wait_for_function("id => document.querySelector('#decision-history-list')?.innerText.includes(id)", arg=decision_id, timeout=3000)
            assert int(desktop.locator("#decision-history-count").inner_text().split()[0]) == 1, "operator decision count did not refresh"
            assert decision_id in desktop.locator("#decision-history-list").inner_text(), "operator decision history does not show its recommendation ID"
            assert desktop.locator(f'#recommendation-list button[data-recommendation-id="{decision_id}"][aria-pressed="true"]').count() == 1, "selected operator decision is not reflected on the recommendation"
        desktop.locator("[data-view='simulator']").click()
        desktop.locator("#scenario-name").fill("UX Validation Integrated Scenario")
        desktop.locator("#save-current-scenario").click()
        desktop.wait_for_timeout(100)
        saved_card = desktop.locator(".saved-scenario-card").filter(has_text="UX Validation Integrated Scenario")
        assert saved_card.count() == 1, "saved scenario does not appear in the scenario notebook"
        assert saved_card.get_by_role("button", name=re.compile("Load saved scenario")).count() == 1, "saved scenario does not expose a load action"
        with desktop.expect_download() as saved_export_info:
            saved_card.get_by_role("button", name=re.compile("Export saved scenario")).click()
        saved_export = saved_export_info.value
        saved_export_path = ROOT / "validation/phase5-saved-scenario.json"
        saved_export.save_as(str(saved_export_path))
        assert json.loads(saved_export_path.read_text(encoding="utf-8")).get("source") == "simulation_synthetic", "saved-scenario export lost its provenance"
        saved_card.get_by_role("button", name=re.compile("Load saved scenario")).click()
        desktop.wait_for_timeout(100)
        assert desktop.locator("#scenario-name").input_value() == "UX Validation Integrated Scenario", "loading a scenario did not restore its editable name/configuration context"
        assert desktop.locator(".saved-scenario-card").filter(has_text="re-run on load").count() == 1, "saved scenario does not disclose re-run semantics"
        with desktop.expect_download() as current_json_info:
            desktop.locator("#export-current-scenario-json").click()
        current_json_path = ROOT / "validation/phase5-current-scenario.json"
        current_json_info.value.save_as(str(current_json_path))
        assert json.loads(current_json_path.read_text(encoding="utf-8")).get("source") == "simulation_synthetic", "current JSON export is missing simulation provenance"
        with desktop.expect_download() as current_csv_info:
            desktop.locator("#export-current-scenario-csv").click()
        current_csv_path = ROOT / "validation/phase5-current-scenario.csv"
        current_csv_info.value.save_as(str(current_csv_path))
        assert "metrics.effective_uptime_percent" in current_csv_path.read_text(encoding="utf-8"), "current CSV export is missing simulator metrics"
        desktop.screenshot(path=str(ROOT / "validation/phase5-simulator.png"), full_page=True)

        mobile = browser.new_page(viewport={"width": 390, "height": 844}, device_scale_factor=1)
        mobile.on("pageerror", lambda error: errors.append(str(error)))
        mobile.set_content(html, wait_until="domcontentloaded", timeout=15000)
        mobile.wait_for_timeout(700)
        assert mobile.locator("#kpi-stations").inner_text() != "—", "mobile KPIs did not render"
        mobile_columns = mobile.locator("#network-kpis").evaluate("element => getComputedStyle(element).gridTemplateColumns.split(' ').length")
        assert mobile_columns == 2, f"mobile KPI grid should use two balanced columns, got {mobile_columns}"
        mobile.screenshot(path=str(ROOT / "validation/phase3-mobile-overview.png"), full_page=True)
        for view in ("operations", "simulator"):
            mobile.locator(f'[data-view="{view}"]').click()
            mobile.wait_for_timeout(80)
            assert mobile.locator("body").evaluate("element => element.scrollWidth <= window.innerWidth + 1"), f"mobile horizontal overflow in {view}"
            mobile.screenshot(path=str(ROOT / f"validation/phase3-mobile-{view}.png"), full_page=True)
        assert mobile.locator("#scenario-name").is_visible(), "mobile scenario name field is not visible"
        assert mobile.locator("#save-current-scenario").is_visible(), "mobile scenario save action is not visible"
        mobile.locator("#scenario-name").fill("Mobile UX Scenario")
        mobile.locator("#save-current-scenario").click()
        mobile.locator(".saved-scenario-card").filter(has_text="Mobile UX Scenario").wait_for(state="visible", timeout=3000)
        assert mobile.locator("body").evaluate("element => element.scrollWidth <= window.innerWidth + 1"), "mobile scenario library causes horizontal overflow"
        mobile.screenshot(path=str(ROOT / "validation/phase5-mobile-simulator.png"), full_page=True)

        # Basic accessible-control contract: labelled search/filter/slider controls and a named main nav.
        assert desktop.locator('nav[aria-label="Main workspaces"]').count() == 1, "main workspace navigation is unnamed"
        for selector in ("#station-search", "#station-filter", "#risk-type-filter", "#target-station", "#additional-docks", "#charger-ratio", "#demand-multiplier", "#power-cap", "#fault-rate", "#ambient-temp", "#simulate-rental-request", "#simulate-dock-return-request", "#apply-config", "#run-integrated-scenario", "#reset-simulator", "#scenario-name", "#save-current-scenario", "#export-current-scenario-json", "#export-current-scenario-csv"):
            control = desktop.locator(selector)
            has_name = control.evaluate("element => Boolean(element.getAttribute('aria-label') || element.labels?.length || element.innerText?.trim())")
            assert control.count() == 1 and has_name, f"control has no accessible name: {selector}"
        if desktop.locator(".fallback-marker").count():
            marker = desktop.locator(".fallback-marker").first
            assert marker.get_attribute("role") == "button" and marker.get_attribute("aria-label"), "fallback map marker is not keyboard/screen-reader accessible"
        desktop.wait_for_timeout(3400)  # allow transient action toasts to clear before evidence capture
        desktop.locator('[data-view="operations"]').click()
        history_summary = desktop.locator(".decision-history summary")
        if history_summary.count() and not desktop.locator(".decision-history").evaluate("element => element.open"):
            history_summary.click()
        desktop.screenshot(path=str(ROOT / "validation/phase5-operations.png"), full_page=True)
        mobile.locator('[data-view="operations"]').click()
        mobile.wait_for_timeout(80)
        assert mobile.locator("#forecast-model-status").is_visible(), "mobile forecast model status is hidden"
        assert mobile.locator("body").evaluate("element => element.scrollWidth <= window.innerWidth + 1"), "mobile forecast panel causes horizontal overflow"
        mobile.screenshot(path=str(ROOT / "validation/phase4-mobile-operations.png"), full_page=True)
        if errors:
            raise AssertionError("browser runtime errors: " + repr(errors))
        browser.close()
    print("UI validation passed: desktop/mobile workspaces, recommendation decisions/history, scenario save/load, JSON/CSV exports, responsive controls, model provenance and browser runtime checks.")


if __name__ == "__main__":
    main()

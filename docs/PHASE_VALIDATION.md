# Bike Station phase validation record

This document records implementation and verification evidence. A host pass is not a QNX target pass.

## Phase 1 — QNX and data foundation

### Implemented

- GBFS discovery and adapters for Toronto's published GBFS 3.0, GBFS 2.3 and legacy GBFS v1.1 discovery/feed layouts.
- Feed-name normalization for legacy space-separated feed names.
- English-preferred localized station and region names.
- Station information, station status, system regions and vehicle types parsing.
- Mechanical/electric-assist/unclassified inventory breakdown when type-level counts and type definitions are published.
- Legacy field aliases including `id`, `long`, `nbBikes`, `nbEmptyDocks`, `installed` and millisecond `lastCommWithServer`.
- Station coordinate/count validation, orphan and missing status reporting, and per-station freshness classification.
- `--snapshot-output` for deterministic offline adapter testing.
- Shared-memory snapshot reads/writes protected by POSIX record locks.
- HTTP UI server defaults to `127.0.0.1`, does not emit wildcard CORS, caps concurrent clients and request bodies, and uses socket timeouts.
- Local launcher waits for analytics and simulator readiness instead of sleeping a fixed duration.
- QNX build preflight script checks the active SDP environment, compiler drivers and target dependencies.

### Logic verification

- `tests/test_gbfs_adapters.py`: passed for GBFS 3.0, GBFS 2.3 and legacy v1.1; includes localized fields, vehicle type classification, regions, malformed coordinates, unmatched station status and stale timestamp coverage.
- `tests/smoke_test.py`: passed for service readiness, network and analytics payloads, simulator telemetry, integrated scenario, charging constraints, return/release transitions, invalid transition rejection and same-origin HTTP behaviour.
- CTest: 1/1 registered adapter test passed.

### UX/UI verification

- Desktop layout rendered from the three-workspace application shell using captured local API responses.
- Network Overview station KPIs, map fallback, station table and availability chart rendered.
- Navigation between Network Overview, Operations and Dock Simulator worked.
- Dock grid rendered.
- Mobile 390px viewport rendered without horizontal page overflow.
- Browser page reported no JavaScript exceptions.
- Screenshots: `validation/phase1-desktop.png`, `validation/phase1-simulator.png`, `validation/phase1-mobile.png`.

### Not verified / blocked

- QNX cross-compilation and runtime: not executed because QNX SDP 8.0, `QNX_HOST`, `QNX_TARGET` and the target json-c/libcurl dependencies are not installed in this workspace. `scripts/qnx-build.sh x86_64` correctly stops at the environment preflight.
- Toronto live endpoint runtime: not tested from this workspace because external DNS/network access was unavailable. Feed contracts were validated offline using fixtures. The current publisher discovery document was independently inspected during design research.
- Real ridership import/training: not part of Phase 1.

### Gate decision

**Phase 1 host gate: PASS.**

**Phase 1 QNX target gate: BLOCKED pending a configured QNX SDP 8.0 build host and target sysroot.** This is an environment prerequisite, not evidence of a failed QNX build.

## Phase 2 — Historical network intelligence

### Implemented

- Persistent append-only normalized station snapshot archive with a rotated backup, configurable 1–72 hour retention and configurable archive size limit.
- Archive recovery after `surge_opt_engine` restart.
- Separate 15-minute and 30-minute station bike/dock velocity calculations using independent window baselines and a 75% minimum time-coverage threshold.
- Per-station 24-hour zero-bike and zero-return-dock durations, plus current continuous zero-duration measurements.
- Dead-zone accounting only counts periods while the station is accepting the corresponding transaction; stale/unavailable station records do not inflate current empty/full counts.
- Stale, invalid, incomplete, missing and unknown station status suppresses countdowns and is represented as insufficient data in the UI.
- Network trend series for 15m, 1h, 6h and 24h, based on persisted timestamped snapshots, with source labels and available sample coverage.
- UI now displays 15m/30m rates, history coverage, observations, empty/full duration, stale/incomplete station counts and selected-range trend points.
- Schematic map markers are numbered, keyboard-selectable and screen-reader labelled in no-Leaflet fallback mode.

### Logic verification

- `tests/test_history_analytics.py`: passed archive recovery; separate 15m/30m rates; range-limited trend series; 24-hour and current zero-duration calculations; stale-data countdown suppression; stale/incomplete counting; and non-renting/non-returning station exclusion from dead-zone counts.
- `tests/test_gbfs_adapters.py`: passed GBFS 3.0, 2.3 and legacy v1.1 fixture contracts.
- CTest: 2/2 registered tests passed.
- `tests/smoke_test.py`: all 32 host end-to-end checks passed after phase 2 changes.

### UX/UI verification

- `tests/ui_visual_qa.py`: passed desktop and 390px mobile checks using actual local API payloads.
- Verified KPI values, station table, data-quality KPI, nonempty historical trend plot, 1h range selector, 15m/30m station metrics, zero-bike duration detail, workspace navigation and dock grid.
- Verified two-column mobile KPI layout and no horizontal page overflow across all three workspaces.
- Verified accessible names for the main filters, station selector and simulator controls; fallback map markers support keyboard activation and accessible labels.
- Browser runtime error collection was empty.
- Visual evidence: `validation/phase2-overview.png`, `validation/phase2-operations.png`, `validation/phase2-simulator.png`, `validation/phase2-mobile-overview.png`, `validation/phase2-mobile-operations.png`, and `validation/phase2-mobile-simulator.png`.

### Gate decision

**Phase 2 host logic and UX/UI gate: PASS.**

## Phase gate tracking

Phases 1–5 are recorded sequentially below. The QNX target gate from Phase 1 remains blocked until a supported SDP 8.0 toolchain/sysroot is available.

## Phase 3 — Complete smart-dock simulator and capacity metrics

### Implemented

- Virtual dock count now follows the selected station's published capacity when available, with an explicit 20-port baseline assumption when the source does not publish capacity; user-added docks are applied separately.
- Signature scenario fault allocation affects both occupied virtual bike ports and empty virtual return docks. The simulator publishes separate `blocked_bikes` and `blocked_docks` values.
- Scenario analytics apply the synthetic overlay to effective bike inventory and effective return-dock capacity separately. Observed GBFS inventory remains unchanged.
- Bike depletion and return saturation are calculated independently before and after the scenario overlay.
- Added virtual rider rental and return events. Unfulfilled rentals and blocked returns are cumulative scenario counters.
- Added e-bike readiness as the share of simulated in-service e-bikes at or above the configured 80% state-of-charge threshold.
- Added cumulative transitions into charging-throttled state, requested/delivered power reporting, and power-cap enforcement.
- Effective uptime is now scoped to the current simulator configuration/scenario rather than process lifetime; controller timing counters remain cumulative.
- Corrected the periodic controller loop so its first measured interval begins after the first scheduled wait, avoiding an artificial first-sample jitter spike.
- The dashboard now displays delivered charging load, requested load and power cap separately; all simulator KPIs and scenario overlays remain explicitly marked as simulated.
- Added accessible names to virtual dock port controls and service-event buttons.

### Logic verification

- Host build: passed.
- `tests/smoke_test.py`: all 42 end-to-end assertions passed.
- Verified the integrated depletion scenario isolates occupied bike ports and empty return docks separately, updates effective capacities, and preserves observed inventory.
- Verified a second independent scenario escalates `DEMO-004` from `watch_saturation` to `critical_saturation` without misclassifying bike depletion.
- Verified station base capacity plus added docks, cumulative power-throttling transitions, e-bike charge readiness, effective uptime, delivered power not exceeding the power cap, unfulfilled rental recording, blocked-return recording, valid arrival/release transitions and invalid transition rejection.
- CTest: 2/2 registered contract tests passed (GBFS adapters and history analytics).
- JavaScript syntax validation: passed.

### UX/UI verification

- `tests/ui_visual_qa.py`: passed desktop and 390px mobile checks.
- Verified all eight simulator KPI values, rental/return event controls, station-capacity explanation, integrated bike/return risk comparison, effective return-dock overlay, dock grid and accessible virtual-port labels.
- Verified responsive simulator layout without mobile horizontal overflow and checked named simulator controls.
- Browser runtime error collection was empty.
- Visual evidence: `validation/phase3-simulator.png` and `validation/phase3-mobile-simulator.png` (Phase 3 visual run also refreshed the overview and operations checks).
- Manual screenshot inspection found the capacity controls, KPI hierarchy, dock grid, controller diagnostics and integrated scenario legible at desktop and mobile widths. Delivered charging load is shown separately from requested load and the power cap.

### Gate decision

**Phase 3 host logic and UX/UI gate: PASS.**

**QNX target verification remains blocked** pending QNX SDP 8.0 toolchain/sysroot availability.


## Phase 4 — Historical demand forecasting and constrained optimization

### Implemented

- Added a CSV/ZIP/directory importer for City-style trip data. It normalizes station IDs and timestamps, deduplicates trip IDs, rejects malformed/short trips, and outputs continuous hourly network aggregates plus sparse station-hour aggregates.
- Added optional training dependencies (`requirements-ml.txt`) and a chronological 80/20 gradient-boosted regression pipeline for hourly network departures and arrivals.
- Exported compact decision-tree arrays for C++ inference; Python/scikit-learn is not required by the QNX runtime.
- Added training-period-only calendar lag profiles and station-hour allocation shares. Holdout-period station rows are explicitly excluded, model schema version 2 requires the training-only profile window, and the C++ loader rejects artifacts whose station-profile window overlaps the holdout.
- Added chronological holdout MAE/RMSE and a weekday/hour historical baseline comparison for departures and arrivals.
- C++ analytics loads the exported model, allocates network forecasts to station-hour shares and publishes forecast metadata and station-level outlooks.
- Forecasts that do not beat the weekday/hour baseline for both departures and arrivals remain exploratory. They are displayed with a caution state and do not escalate operational risk or set transfer quantities.
- Rebalancing now supports a configurable vehicle carrying capacity and both bike-depletion replenishment and return-capacity overflow recommendations.
- Corrected return-overflow urgency to reflect the saturated source station, not the safe recipient.
- Operations UI now displays training/holdout coverage, MAE against baseline, the station-profile training cutoff and an exploratory/caution status where appropriate.

### Logic verification

- `tests/test_ridership_pipeline.py`: passed CSV/ZIP import, City-style header mapping, duplicate and invalid row filtering, hourly continuity, station-hour profiles, chronological GBRT training, chronological holdout metrics, model export/inference parity and holdout-only station exclusion.
- Deliberately appended an extreme `HOLDOUT-ONLY` station record after the training cutoff; it was excluded from the exported station profiles.
- C++ inference smoke test loaded the exported model, generated station forecasts, bounded probabilities and exposed baseline/profile-window metadata.
- Verified non-baseline-beating forecasts are not used to escalate station risk or determine donor transfer quantities.
- Verified saturation-overflow urgency reflects the saturated source and respects configured vehicle capacity.
- `tests/smoke_test.py`: all end-to-end assertions passed, including the Phase 3 charging, port transition, fault-isolation and integrated scenario tests.
- CTest: 3/3 registered contract tests passed, including the optional ridership/model test because NumPy and scikit-learn are installed in the host environment.
- `node --check frontend/js/app.js`: passed.

### UX/UI verification

- `tests/ui_visual_qa.py`: passed desktop and 390px mobile rendering against the model-enabled local API.
- Verified model name/status, chronological holdout metadata, model-vs-baseline metrics, training-only station-profile cutoff and exploratory caution state.
- Verified station forecast stats and explicit exploratory wording when the model does not beat the baseline.
- Verified return-capacity overflow cards display the source station's Watch/Critical urgency rather than the recipient's Normal risk.
- Verified responsive workspace navigation, dock simulator controls, accessible control names, no mobile horizontal overflow and no browser JavaScript exceptions.
- Visual evidence: `validation/phase4-operations.png` and refreshed mobile/overview/simulator captures.
- Manual screenshot inspection confirmed the caution panel is visually distinct, forecast metrics remain readable and overflow urgency is correctly displayed.

### Data limitation

- No actual Toronto historical ridership CSV/ZIP resource was supplied to this workspace. The importer and training pipeline were validated using a deterministic synthetic test fixture only. The generated test model is stored under `.run/` and must not be presented as a trained Toronto model. Real operational forecasting requires importing the actual City trip records and reviewing their holdout metrics.
- Road-network travel-time routing remains out of scope; recommendations use straight-line Haversine distance.

### Gate decision

**Phase 4 host logic and UX/UI gate: PASS.** The data-import/model workflow is implemented and tested with synthetic fixtures; real Toronto model training remains pending real trip data.

**QNX target verification remains blocked** pending QNX SDP 8.0 toolchain/sysroot availability.

## Phase 5 — Competition readiness, saved decisions and scenario notebook

### Implemented

- Added stable recommendation identifiers and persistent operator decisions (`reviewed`, `accepted`, `declined`) with timestamps, optional notes and donor/recipient provenance.
- Decision writes are accepted only when the recommendation ID is present in the current optimizer result; unsupported, stale/fabricated IDs and notes over 240 characters are rejected.
- Added append-only JSONL persistence for operator decisions and saved scenarios, with a bounded last-500-record API view and restart recovery.
- Added a saved scenario notebook. Records retain virtual simulator configuration and metrics, target station metadata, observed network source/snapshot timestamp and observed station inventory separately from synthetic simulator outputs.
- Added scenario reapply/re-run and JSON export for saved records, plus JSON and CSV export for the current simulator scenario.
- Scenario restoration is explicitly `reconfigure_and_rerun`: it reapplies the saved virtual configuration and reruns an integrated synthetic scenario where applicable. It does not claim to restore exact per-port controller memory or physical equipment state.
- Added a simulator IPC `ping` readiness command that returns without changing controller state. The launcher waits for this response, avoiding a startup race where shared-memory telemetry could be ready before the IPC listener.
- Tightened local HTTP security: loopback-only binding, no wildcard CORS, bounded body/request size, bounded clients and same-origin operation. Oversized requests return HTTP 413.
- Added scenario and decision API endpoints and documented the local JSONL state directory.
- Updated browser controls with explicit accessible names, re-run wording, scenario provenance and responsive notebook layout.
- Added a consolidated `scripts/validate-host.sh` workflow for a repeatable host build and validation pass.

### Logic verification

- Host C++ build: passed.
- CTest: 3/3 contract suites passed (GBFS adapter fixtures, history analytics, and optional ridership/model contracts in this environment).
- `tests/smoke_test.py`: passed after Phase 5 changes. It covers IPC ping readiness without a state mutation; 300 KB request rejection (413); same-origin/no-wildcard-CORS behaviour; valid operator decision persistence; rejection of unsupported decisions, oversized notes and stale/fabricated recommendation IDs; scenario-name validation; saved scenario provenance; append-only JSONL persistence; reconfigure/re-run loading; and all existing integrated depletion/saturation, simulator, charging, capacity and controller command checks.
- Manually stopped and restarted the local four-process application; previously saved operator decisions and scenario records remained available from the JSONL state archive.
- Verified the UI server exits with its explicit error when asked to bind to `0.0.0.0`.
- `node --check frontend/js/app.js` and Python compilation checks: passed.
- Host simulator readiness is reported through a non-mutating IPC ping. The host scheduler remains `host_default`; it is not represented as QNX real-time scheduling.

### UX/UI verification

- `tests/ui_visual_qa.py`: passed desktop and 390px mobile browser checks.
- Exercised recommendation review/decision persistence and expanded operator decision history.
- Exercised scenario save, saved-scenario listing, scenario reapply/re-run, saved JSON export, current scenario JSON export and CSV export.
- Confirmed scenario provenance is present in exports and the UI explicitly explains that loading reapplies configuration and reruns a synthetic scenario rather than restoring an exact controller state.
- Verified desktop operations decision history and rebalancing cards; inspected `validation/phase5-operations.png`.
- Verified mobile scenario save and responsive notebook controls; inspected `validation/phase5-mobile-simulator.png`.
- Verified no horizontal overflow at 390px, required form/button names, and no browser JavaScript exceptions.
- Visual evidence: `validation/phase5-operations.png`, `validation/phase5-simulator.png`, `validation/phase5-mobile-simulator.png`, `validation/phase5-saved-scenario.json`, `validation/phase5-current-scenario.json` and `validation/phase5-current-scenario.csv`.

### Remaining limitations

- QNX SDP 8.0 target compilation and execution have not been performed in this workspace because the QNX toolchain/sysroot is unavailable. The QNX-specific IPC and scheduling path remains source-level/unverified here.
- Live Toronto GBFS runtime connectivity could not be tested in this environment. GBFS parser/version contracts are fixture-tested.
- No real Toronto ridership archive was supplied. The importer and gradient-boosted model pipeline were tested using deterministic synthetic test trips; do not describe the generated test model as a trained Toronto model.
- The prototype is loopback-only and does not implement multi-user authentication or role-based access control. It should not be exposed directly to external networks.
- Scenario reload reapplies configuration and reruns simulation; it is not an exact runtime-state restore.

### Gate decision

**Phase 5 host logic and UX/UI gate: PASS.**

**Overall Phases 1–5 host implementation and validation: PASS.** The separate QNX target verification gate remains **BLOCKED** pending an installed and licensed QNX SDP 8.0 toolchain and target sysroot.



## Consolidated sequential host validation

After completing Phases 1 through 5, the repeatable `scripts/validate-host.sh` workflow was run from a stopped application state and exited successfully. The final run completed:

- CMake host release build.
- CTest: 3/3 registered contract suites passed (GBFS adapters, history analytics and ridership/model pipeline).
- API and simulator smoke suite: 70 assertions passed, including IPC readiness, request limits, persistent decisions/scenarios, integrated depletion/saturation, simulator commands, charging and capacity constraints.
- Browser UX/UI suite: passed at desktop and 390px mobile widths, including recommendation decisions/history, saved scenario reapply/re-run, JSON/CSV exports, accessibility-name checks, responsive layout and browser runtime checks.
- JavaScript syntax and Python compilation checks: passed.

The validation runner now discovers a system Chromium binary when available, or uses Playwright's managed Chromium after installation. It isolates its JSONL state and snapshot archive from normal developer data.

**Final host validation: PASS.** This does not change the separate **QNX target verification: BLOCKED** status. A real QNX SDP 8.0 toolchain, target sysroot and compatible target dependencies are still required to compile and execute the QNX-specific branch. Live Toronto feed connectivity and real Toronto historical model training also remain unverified in this workspace.

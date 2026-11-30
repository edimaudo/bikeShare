# Bike Station

**Predictive bike-share operations and QNX edge simulation**

Bike Station is a software-only prototype for Toronto bike-share operations. It combines GBFS station telemetry, station-risk analysis, rebalancing recommendations, and a simulated smart-dock controller. The controller is designed to run as an independent C++17 process on QNX SDP 8.0.

> **Data and hardware disclaimer:** the repository includes a clearly labelled synthetic demonstration network. Synthetic bike counts, station velocities, virtual dock states, charging power, temperatures, fault events and controller simulation values are not actual Bike Share Toronto observations or physical equipment measurements. No physical dock, lock actuator, charger, sensor or electrical equipment is connected.

## Product workspaces

1. **Network Overview** — station inventory, geographic distribution, network KPIs, station status and availability profile.
2. **Operations** — depletion/saturation risk ranking, countdown estimates, risk explanations and advisory donor/recipient rebalancing recommendations.
3. **Dock Simulator** — virtual docking-port state machine, charging/power constraints, fault injection, QNX controller diagnostics and the integrated predictive-fault scenario.

## Architecture

Four independent C++17 processes are included:

| Process | Responsibility |
|---|---|
| `gbfs_ingest` | GBFS discovery, HTTPS polling, feed parsing, normalization and station snapshot publication |
| `surge_opt_engine` | Rolling inventory velocity, station risk classification, donor/recipient matching and scenario impact analysis |
| `smart_dock_sim` | Virtual port state machine, charging simulation, power constraints, fault isolation and controller timing measurements |
| `bike_station_ui` | HTTP API, browser asset serving and simulator command gateway |

The processes exchange JSON snapshots through POSIX shared memory. The simulator command path uses native QNX message passing (`name_attach`, `name_open`, `MsgReceive`, `MsgSend`, `MsgReply`) when compiled on QNX. The IPC worker parses commands and enqueues fixed-size records in a bounded single-producer/single-consumer queue; the controller loop alone mutates dock state and does not wait on a state mutex shared with the IPC worker. A Unix-domain `SOCK_SEQPACKET` transport is provided for host development and smoke testing.

The dashboard is vanilla HTML, CSS and JavaScript. It does not participate in the simulated controller's execution loop.

## Current implementation status

| Capability | Status in this repository |
|---|---|
| Four C++17 process targets | Implemented; clean Linux host build verified |
| Host development IPC fallback | Implemented; end-to-end smoke-tested |
| QNX native message-passing branch | Implemented in source; must be compiled and tested with QNX SDP 8.0 |
| POSIX shared-memory snapshot transport | Implemented; host-tested; QNX target verification required |
| GBFS 3.0, v2.3 and legacy v1.1 discovery/adapters | Implemented; offline fixture-tested; runtime validation against Toronto endpoint required |
| System regions and vehicle types | Parsed when published; vehicle propulsion types classified when type-level station counts are supplied |
| Legacy GBFS field mapping | Common aliases and millisecond `lastCommWithServer` mapped; fixture-tested |
| Station freshness and schema checks | Implemented for timestamps, coordinates, counts, missing and unmatched status records |
| Local UI API boundary | Loopback by default, no wildcard CORS, bounded client/body limits and socket timeouts |
| Synthetic demo network | Included and explicitly labelled |
| Persistent snapshot history | Implemented with archive rotation, retention controls and restart recovery; host-tested |
| 15/30-minute velocity analytics | Implemented as independent windows with coverage/confidence checks; host-tested |
| 15m/1h/6h/24h availability trends | Implemented from timestamped snapshot history; source/sample coverage displayed |
| Empty/full station duration | Implemented with transaction-status-aware duration accounting; host-tested |
| Stale/incomplete data handling | Countdown suppression, data-quality risk status and network coverage KPI implemented |
| Historical demand model | CSV/ZIP import and chronological gradient-boosted training implemented; real Toronto trip data must be supplied before operational model claims |
| Forecast inference | Compact exported tree model loads in C++ analytics; forecasts are exploratory unless both targets beat the weekday/hour baseline |
| Constrained rebalancing | Bike replenishment and saturation overflow pairing; configurable vehicle capacity; straight-line distance only |
| Phase 3 simulator logic and UX/UI | Host smoke-tested and browser-validated at desktop and mobile widths |
| Road-network route optimization | Not implemented; donor/recipient ranking uses straight-line Haversine distance |
| Dock state machine, arrival/release commands and fault injection | Implemented as software simulation |
| Capacity-linked virtual dock count | Uses selected station capacity when published, plus configurable additional docks |
| Simulated service metrics | Unfulfilled rentals, blocked returns, e-bike charge readiness, throttling events and effective uptime implemented |
| Separate bike/dock fault overlays | Implemented; observed GBFS inventory is preserved and depletion/saturation are classified independently |
| Integrated predictive-fault scenario | Host-tested with both depletion and saturation scenarios |
| Operator decision history | Stable recommendation IDs; reviewed/accepted/declined decisions persist in append-only JSONL records |
| Saved scenario notebook | Save, reapply/re-run, and export virtual scenario configurations and result metadata |
| Scenario exports | Current and saved scenario JSON; current scenario CSV |
| Scenario provenance | Observed GBFS source/snapshot metadata is stored separately from synthetic simulator outputs |
| API safety boundary | Loopback-only bind, same-origin API, request/body limits, bounded clients and no wildcard CORS |
| Startup readiness | Health check plus simulator IPC ping before launcher reports ready |
| Physical hardware integration | Out of scope |
| QNX build preflight | Included; confirms SDP environment, compiler and target dependencies before cross-build |
| QNX binary verification | Not performed in this workspace; QNX SDP 8.0 is not installed here |

## Host development prerequisites

- CMake 3.18 or later
- C++17 compiler (GCC or Clang)
- libcurl development package
- json-c development package
- POSIX threads and shared-memory support
- `curl` is not required as a command-line utility; the ingestion process uses libcurl

### Ubuntu / Debian

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build pkg-config libcurl4-openssl-dev libjson-c-dev
```

### macOS host development

QNX SDP 8.0 itself is not supported on macOS as a development host. For a browser/host development build, install Homebrew packages and CMake:

```bash
brew install cmake ninja json-c pkgconf
```

CMake should locate the system libcurl and the Homebrew json-c installation through `pkg-config`. If it cannot find json-c, supply `JSONC_INCLUDE_DIR` and `JSONC_LIBRARY` explicitly. For QNX builds, use a supported Ubuntu or Windows host and the QNX toolchain.

## Build and run a local demonstration

From the repository root:

```bash
./scripts/build-local.sh
./scripts/start-local.sh
```

Open:

```text
http://127.0.0.1:8787
```

Stop all processes:

```bash
./scripts/stop-local.sh
```

The default local mode is **synthetic demo** so that the product is usable without network access. The UI labels this data as synthetic.

### Attempt live Bike Share Toronto GBFS

```bash
./scripts/stop-local.sh
BS_MODE=live ./scripts/start-local.sh
```

The ingestion process attempts to discover and load the configured GBFS 3.0 feeds. If it cannot retrieve or validate the feed, it falls back to the included synthetic demonstration data and logs the fallback. The UI identifies the active source.

Override the discovery URL or HTTP port if needed:

```bash
BS_MODE=live BS_DISCOVERY_URL="https://toronto.publicbikesystem.net/customer/gbfs/v3.0/gbfs.json" BS_HTTP_PORT=8787 ./scripts/start-local.sh
```

Live station velocity estimates require enough timestamped snapshots. The application will not treat synthetic demo velocity values as observed live rates.

## Historical ridership import and model training

The optional demand model is trained outside QNX on a development host. The QNX runtime loads the compact exported JSON tree model and does not require Python, NumPy or scikit-learn.

Install the optional training dependencies:

```bash
python3 -m pip install -r requirements-ml.txt
```

Download the City of Toronto Bike Share Toronto historical trip CSV/ZIP resources, then pass the downloaded files or a directory containing them to:

```bash
./scripts/prepare-forecast.sh /path/to/toronto-trip-data.zip
```

The workflow creates `data/historical/hourly_network.csv`, `data/historical/station_hourly.csv`, `data/historical/station_profiles.json`, `data/historical/import_report.json`, plus `data/models/demand_model.json` and `data/models/training_report.json`.

Training uses a chronological 80/20 holdout and compares gradient-boosted departures/arrivals forecasts with a weekday/hour baseline. Station shares and runtime calendar profiles are computed only from the training period; model schema version 2 rejects profile windows overlapping the holdout. The Operations workspace shows both MAE comparisons. If the model does not beat the baseline for both departures and arrivals, its forecasts are marked exploratory and cannot escalate operational risk or set transfer quantities.

No real Toronto trip archive is included in this repository. The model fixture created by automated tests is synthetic and stored in `.run/`; it is not a Toronto demand model. Do not use it for operational claims.

## QNX SDP 8.0 build preparation

QNX SDP 8.0 is not included in this repository. Install/activate the applicable QNX Everywhere non-commercial license and QNX SDP 8.0 toolchain first. QNX's current QEMU Quick Start Target Image documentation specifies Ubuntu 22.04 or Ubuntu 24.04 for the QEMU image workflow.

The QNX build also requires QNX-compatible target builds of:

- libcurl (TLS-enabled)
- json-c

Those libraries must be installed in the QNX target sysroot. Do not allow CMake to link host Linux libraries into a QNX executable.

### Install and run on a QNX target

Use the project preflight/build wrapper after sourcing the SDP environment and installing target dependencies:

```bash
source ~/qnx800/qnxsdp-env.sh
./scripts/qnx-build.sh x86_64  # or aarch64le
```

After cross-building on the supported host, install the target binaries and assets into a staging directory:

```bash
DESTDIR="$PWD/build/qnx-stage" cmake --install build/qnx8-x86_64 --prefix /usr/local --config Release
```

The staged files will be under `build/qnx-stage/usr/local`. Copy the staged `bin` and `share/bike-station` contents to the corresponding `/usr/local` paths on the QNX target. On the target, set the installed asset paths and start the processes:

```sh
export BS_FRONTEND_DIR=/usr/local/share/bike-station/frontend
export BS_DEMO_FILE=/usr/local/share/bike-station/data/demo/network.json
export BS_HTTP_PORT=8787

/usr/local/bin/gbfs_ingest --demo --demo-file "$BS_DEMO_FILE" --interval 10 &
/usr/local/bin/smart_dock_sim --period-ms 100 &
/usr/local/bin/surge_opt_engine --interval-ms 1000 &
/usr/local/bin/bike_station_ui --port 8787 &
```

To attempt live ingestion on the QNX target, set `BS_DISCOVERY_URL` to the Toronto GBFS 3.0 discovery URL and start `gbfs_ingest` without `--demo`. A reachable feed and working TLS certificate configuration are required; the included synthetic data remains available for offline demonstrations. This target launch sequence is provided for deployment preparation and has not been verified on QNX hardware in this workspace.

### x86_64 cross-build

On a supported Ubuntu development host, source the QNX environment:

```bash
source ~/qnx800/qnxsdp-env.sh
```

Verify the toolchain target:

```bash
q++ -V
```

Configure and build:

```bash
cmake -S . -B build/qnx8-x86_64 \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/qnx8-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/qnx8-x86_64 --parallel
```

### AArch64 little-endian cross-build

```bash
source ~/qnx800/qnxsdp-env.sh
cmake -S . -B build/qnx8-aarch64le \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/qnx8-aarch64le.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/qnx8-aarch64le --parallel
```

The toolchain files use QNX `qcc` / `q++` drivers and QNX target variants. The QNX build has **not** been run in this workspace. If your installed QNX port versions or library paths differ, configure the json-c and libcurl include/library paths for your sysroot.

## API

The `bike_station_ui` process exposes the following local endpoints:

| Method | Endpoint | Description |
|---|---|---|
| GET | `/api/v1/health` | Application service health/source summary |
| GET | `/api/v1/network` | Latest normalized station snapshot |
| GET | `/api/v1/analytics` | Risk calculations and recommendations |
| GET | `/api/v1/simulator` | Virtual dock state and controller measurements |
| POST | `/api/v1/simulator/commands` | Configure capacity/charging, simulate arrivals/releases, reset, or inject/clear a virtual fault |
| POST | `/api/v1/scenarios` | Run the integrated predictive-fault scenario |
| GET | `/api/v1/recommendation-decisions` | Read the latest persisted operator decision history (up to 500 records) |
| POST | `/api/v1/recommendation-decisions` | Record reviewed/accepted/declined for a current recommendation ID |
| GET | `/api/v1/scenarios` | List saved virtual scenario records (up to 500 records) |
| POST | `/api/v1/scenarios/save` | Save current simulator configuration and results with observed network provenance |
| POST | `/api/v1/scenarios/load` | Reapply a saved configuration or re-run its integrated synthetic scenario |

POST bodies are JSON. Simulator commands are acknowledged when queued and applied on a controller tick. The response includes a `command_id`; `/api/v1/simulator` reports the last applied/rejected command through `last_command_id`, `last_command_status` and `last_command_message`. Supported `action` values are `configure`, `simulate_arrival`, `request_release`, `inject_fault`, `clear_fault`, `run_signature_scenario`, `stop_scenario`, and `reset`.

### API security and local persistence

The prototype HTTP server binds to `127.0.0.1` only and rejects non-loopback bind addresses. It does not enable wildcard CORS, caps concurrent clients and request/body sizes, and applies socket timeouts. The current API is a local development interface, not an authenticated multi-user service. Do not expose it directly to a LAN or the public internet; use a properly secured deployment boundary if remote access is needed.

Operator decisions and saved scenarios are persisted as append-only JSONL files under `BS_STATE_DIR` (default: `.run/state`). Override that directory before launch to choose another local persistence location. The UI shows the latest records returned by the API. Scenario loading reapplies saved settings and reruns an integrated synthetic scenario when applicable; it does not restore an exact controller memory image or per-port runtime state.

## Integrated signature scenario

The **Run integrated scenario** action:

1. Selects a station from the current snapshot.
2. Captures its observed rentable-bike count.
3. Applies the selected synthetic demand multiplier to the scenario-only forecast rate; the observed inventory and baseline velocity remain unchanged.
4. Injects one or more virtual docking-port faults based on the configured fault rate.
5. Isolates affected virtual ports in `smart_dock_sim` and publishes their virtual capacity impact.
6. Publishes a separate simulated blocked-bike overlay.
7. Causes the analytics engine to recalculate scenario-effective inventory, risk and donor/recipient recommendations without mutating the original GBFS snapshot.
8. Displays the observed and scenario-effective inventory, blocked virtual bikes, adjusted demand rate, before/after risk and controller diagnostics.

The scenario does not command a physical dock or dispatch a rebalancing vehicle.

## Test

Start the local services, then run:

```bash
python3 tests/smoke_test.py
python3 tests/test_ridership_pipeline.py
python3 tests/ui_visual_qa.py  # requires Playwright and Chromium
ctest --test-dir build/host-release --output-on-failure
```

Or run the complete host build, CTest, API/simulator smoke suite and desktop/mobile browser UX checks in one command:

```bash
python3 -m pip install -r requirements-dev.txt
python3 -m playwright install chromium
./scripts/validate-host.sh
```

The validation script automatically uses `chromium`, `chromium-browser` or `google-chrome` when one is available on `PATH`; otherwise it uses Playwright's managed Chromium. Set `PLAYWRIGHT_CHROMIUM_EXECUTABLE` to select a specific browser binary.

The smoke test checks API and simulator IPC readiness, same-origin HTTP behaviour, request-size rejection, network and analytics payloads, scheduler provenance, integrated scenario behaviour, before/after risk, preservation of observed inventory, rebalancing recalculation, operator decision validation and persistence, saved-scenario provenance/reload, dock arrival/release transitions, invalid-transition rejection, charging throttling, power-cap enforcement and simulator reset. The Phase 5 API persists decision/scenario JSONL records across service restarts. GBFS adapters are also tested offline against v3.0, v2.3 and legacy v1.1 fixtures using `python3 tests/test_gbfs_adapters.py` or CTest. The host build reports `host_default` scheduling; it does not claim QNX real-time scheduling. See `docs/PHASE_VALIDATION.md` for evidence and remaining environment limitations.

## Data provenance and attribution

- Bike Share Toronto GBFS discovery URL: <https://toronto.publicbikesystem.net/customer/gbfs/v3.0/gbfs.json>
- Supplied City of Toronto station JSON resource: <https://ckan0.cf.opendata.inter.prod-toronto.ca/dataset/2b44db0d-eea9-442d-b038-79335368ad5a/resource/5c1c2c06-d27f-47b7-ae82-926a6d23d76f/download/bike-share-json.json>
- Supplied City of Toronto GBFS general feed specification JSON: <https://ckan0.cf.opendata.inter.prod-toronto.ca/dataset/2b44db0d-eea9-442d-b038-79335368ad5a/resource/b69873a1-c180-4ccd-a970-514e434b4971/download/bike-share-gbfs-general-bikeshare-feed-specification.json>
- City of Toronto Bike Share Toronto Ridership Data: <https://open.toronto.ca/dataset/bike-share-toronto-ridership-data/>
- GBFS specification: <https://gbfs.org/documentation/reference/>

The Bike Share Toronto feed is listed in the Mobility Database with CC BY 4.0 attribution. Confirm the current publisher terms and provide required attribution when redistributing or publishing derived data: <https://mobilitydatabase.org/feeds/gbfs/gbfs-bike_share_toronto>.

## GitHub upload

This project is ready to be placed in a Git repository. Build directories, runtime logs and PID files are excluded by `.gitignore`.

```bash
git init
git add .
git commit -m "Initial Bike Station QNX project"
```

Create an empty GitHub repository, then add its remote and push the branch using the commands GitHub provides for your repository.

# IPC and API contracts

## Shared-memory regions

| Name | Writer | Readers | Payload |
|---|---|---|---|
| `/bike_station_network` | `gbfs_ingest` | analytics, UI | normalized GBFS station snapshot |
| `/bike_station_analytics` | `surge_opt_engine` | UI | station risks, recommendations, integrated overlay |
| `/bike_station_simulator` | `smart_dock_sim` | analytics, UI | virtual ports, events and controller metrics |

## Simulator IPC commands

Commands are JSON objects with an `action` field. The IPC worker parses the JSON and copies validated, fixed-size fields into a bounded single-producer/single-consumer queue. The controller loop applies queued commands; it does not parse incoming JSON or acquire a mutex shared with the IPC worker. The HTTP response indicates queue acceptance and returns a `command_id`. Poll `/api/v1/simulator` until `last_command_id` reaches that value; `last_command_status` is then `applied` or `rejected`. At most eight commands are drained per controller tick.

### Configure

```json
{
  "action": "configure",
  "additional_docks": 4,
  "charger_ratio": 0.4,
  "demand_multiplier": 1.5,
  "power_cap_kw": 3.0,
  "fault_rate_percent": 5,
  "ambient_temp_c": 32
}
```

### Simulate a bike return

```json
{"action":"simulate_arrival","port_id":14}
```

The selected virtual port must be in `EMPTY_READY`. It transitions to `CHARGING_ACTIVE` if charging is enabled for that port, otherwise to `OCCUPIED_LOCKED`.

## Request a release

```json
{"action":"request_release","port_id":7}
```

The selected port must be occupied or charging and not fault-isolated. It transitions to `RELEASE_PENDING`; the simulation completes the release sequence on a later controller tick.

## Inject fault

```json
{"action":"inject_fault","port_id":7,"fault":"jammed_latch"}
```

### Clear fault

```json
{"action":"clear_fault","port_id":7}
```

### Run integrated scenario

```json
{"action":"run_signature_scenario","station_id":"DEMO-009","demand_multiplier":3.0,"fault_rate_percent":20}
```

### Stop scenario / reset

```json
{"action":"stop_scenario"}
```

```json
{"action":"reset"}
```

## HTTP API

See the root README for the complete route list. HTTP requests are accepted by `bike_station_ui`; the frontend never has direct access to the QNX IPC namespace or shared-memory regions.

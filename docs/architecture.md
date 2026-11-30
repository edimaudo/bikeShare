# Architecture

## Runtime processes

### gbfs_ingest

- Discovers feed URLs from the GBFS `gbfs.json` document.
- Retrieves `station_information` and `station_status` with libcurl.
- Normalizes legacy and GBFS 3.0 field names into the internal station shape.
- Publishes one versioned JSON snapshot to `/bike_station_network` shared memory.
- Uses the synthetic `data/demo/network.json` only in demo mode or as a visible fallback after live ingestion failure.

### surge_opt_engine

- Reads the network and simulator shared-memory regions.
- Maintains in-memory timestamped station observations.
- Uses synthetic demo velocity profiles only when source is `demo_synthetic`.
- Uses observed rolling changes when live snapshots have accumulated.
- Calculates risk, estimates time to empty/full and creates advisory donor/recipient pairs.
- Applies simulated blocked-bike overlays to derived scenario values only. It never changes the source network snapshot.
- Publishes to `/bike_station_analytics`.

### smart_dock_sim

- Owns the virtual docking-port state machine.
- Runs a periodic software simulation loop. The controller loop does not parse JSON or wait on a mutex shared with the IPC worker; it drains at most eight queued commands per tick.
- Publishes `/bike_station_simulator`.
- Receives commands over QNX native message passing on QNX, or a Unix-domain socket server in host mode. The IPC worker parses commands and places fixed-size command records into a bounded single-producer/single-consumer queue; only the controller loop mutates dock state.
- Simulates charging, power constraints, thermal derating and fault isolation.
- Records controller loop timing in the current execution environment.

### bike_station_ui

- Serves the browser frontend and the versioned HTTP API.
- Reads normalized shared-memory snapshots.
- Sends simulator commands through the process IPC adapter.
- Does not run in the controller's timing-critical path.

## Shared-memory contract

Each shared memory area is a fixed-size region containing:

- 64-bit sequence counter.
- 64-bit payload length.
- Bounded JSON payload.

A single writer publishes using a seqlock-style sequence update. Readers retry if the sequence is odd or changes while copying. The prototype uses one writer per region.

Regions:

- `/bike_station_network`
- `/bike_station_analytics`
- `/bike_station_simulator`

## Process communication

The simulator command interface uses a request/response adapter. On QNX it registers a name with `name_attach` and uses `MsgReceive` / `MsgReply`; clients use `name_open` / `MsgSend`. Host development uses Unix-domain `SOCK_SEQPACKET` at `/tmp/bike_station_smart_dock_sim.sock`.

The shared-memory data plane is separate from the command plane. The browser never writes directly into shared memory.

## Scheduling

The simulator loop uses a configurable period (default 100 ms). On QNX, the controller attempts to configure a SCHED_FIFO policy with a configurable priority. Failure to obtain the requested scheduling policy is logged; it must not be presented as real-time operation if the policy was not applied.

The Linux development build does not enable QNX scheduling. Its timing data is host-process telemetry only. Command acknowledgements distinguish queue acceptance from controller application; the telemetry snapshot reports the last applied/rejected command ID and result.

## Data separation

All network records identify `source` as `gbfs_live` or `demo_synthetic`. The simulator is always `simulation_synthetic`. Derived analytics identify their source. Simulated port faults are applied as separate overlays and must not modify observed station inventory.

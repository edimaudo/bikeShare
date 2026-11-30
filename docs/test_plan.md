# Test plan

## Host smoke tests

Run `scripts/start-local.sh`, then `python3 tests/smoke_test.py`.

The smoke test verifies:

1. API health response.
2. Network station snapshot.
3. Analytics station list and recommendation shape.
4. Simulator port grid and controller metrics.
5. Integrated scenario command, demand-multiplier forecast overlay and blocked-bike impact.
6. Capacity expansion and power/thermal throttling under a constrained cap.
7. Simulated bike return and release state transitions.
8. Invalid transition rejection and simulator reset.
9. Host scheduling telemetry explicitly reports that QNX scheduling is not active.

## Required QNX target verification

The following are not verified by the host build and must be run on QNX SDP 8.0:

- Compile all four processes using the QNX q++ toolchain.
- Confirm `name_attach` / `name_open` / `MsgSend` / `MsgReceive` / `MsgReply` behaviour.
- Confirm POSIX shared-memory map/read/write behaviour.
- Confirm the simulator scheduling policy is successfully configured.
- Confirm no UI/ingestion failure terminates `smart_dock_sim`.
- Record controller execution time, jitter, deadline misses and test duration.

## Fault cases

- Feed timeout and HTTP error.
- Malformed discovery JSON.
- Missing station information or status feed.
- Inconsistent station IDs.
- Invalid station counts/coordinates.
- Stale station data.
- Simulator receives an unknown command.
- Dock fault injection and recovery.
- Charging demand exceeds power cap.
- Simulated temperature exceeds threshold.
- UI disconnects while simulator continues.

## Performance report

Record target image/version, processor configuration, controller period, scheduling policy/priority, test duration, mean/p95/p99/max execution time, maximum jitter, deadline misses and injected workload. Do not generalize QEMU results into physical hardware guarantees.

# Virtual dock state machine

## States

| State | Meaning |
|---|---|
| `EMPTY_READY` | Empty virtual dock ready to receive a bike |
| `OCCUPIED_LOCKED` | Virtual bike is secured |
| `CHARGING_ACTIVE` | Virtual charging is active |
| `CHARGING_THROTTLED` | Virtual charging has been reduced due to power/thermal constraints |
| `RELEASE_PENDING` | Virtual release sequence is pending |
| `FAULT_ISOLATED` | Faulted port is isolated |

`UNKNOWN` is reserved for future invalid/uninitialized state handling; the current simulation initializes every port with a known state.

## Intended transitions

- `EMPTY_READY -> OCCUPIED_LOCKED`: simulated bike arrival.
- `OCCUPIED_LOCKED -> RELEASE_PENDING`: simulated rental/release request.
- `RELEASE_PENDING -> EMPTY_READY`: release sequence completion.
- `OCCUPIED_LOCKED -> CHARGING_ACTIVE`: virtual bike is charge-eligible and the port has a charger.
- `CHARGING_ACTIVE -> CHARGING_THROTTLED`: configured power cap or thermal limit requires derating.
- `CHARGING_THROTTLED -> CHARGING_ACTIVE`: sufficient power/thermal headroom returns.
- Any non-faulted state -> `FAULT_ISOLATED`: synthetic fault injection.
- `FAULT_ISOLATED -> previous valid state`: explicit simulated fault clear.

## Interlocks

- A faulted port cannot process a release request.
- A faulted port contributes no charging power.
- Other ports continue their state-machine cycles.
- A faulted occupied/charging port may represent one blocked virtual bike in the station overlay.
- Clearing a fault restores the prior simulated state; this is a software recovery rule, not a physical safety assertion.

## Charging model assumptions

- A virtual charging port requests 0.25 kW multiplied by the scenario demand multiplier.
- Total delivered power is bounded by the configured power cap.
- A synthetic temperature threshold of 45°C triggers throttling.
- The ambient-temperature input influences the simulated port temperature.

These values are prototype assumptions and are configurable. They are not specifications for Bike Share Toronto hardware.

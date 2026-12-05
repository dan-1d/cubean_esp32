# PID temperature control (`cubean_pid`)

`cubean_pid` closes the loop between the decoded bean temperature and the
roaster's heater. It mirrors the Arduino `PID_v1` controller of the reference
firmware (`SkywalkerRoasterLab/Cubean/src/main.cpp`), so Artisan/HiBean PID
commands behave the same way.

The component has two layers:

| Layer | File | Dependencies |
|---|---|---|
| `PidController` — the algorithm | `include/cubean_pid.hpp`, `src/cubean_pid.cpp` | none (pure C++17, host-testable) |
| `PidLoop` — the FreeRTOS control task | `include/cubean_pid_loop.hpp`, `src/cubean_pid_loop.cpp` | `freertos`, `log` |

`PidLoop` talks to the plant through two interfaces that `HibeanBridge`
implements:

```cpp
class ITemperatureSource { virtual bool read_celsius(float &out) = 0; };
class IHeatSink { virtual void set_heat_percent(std::uint8_t percent) = 0;
                  virtual std::uint8_t heat_percent() const = 0; };
```

## Defaults

There is **no Kconfig menu**. The defaults live in
`components/cubean_pid/include/cubean_pid_config.hpp` as `#ifndef`-guarded
macros, so a build flag can override them:

| Macro | Default | Meaning |
|---|---|---|
| `CUBEAN_PID_KP` | `12.0` | proportional gain |
| `CUBEAN_PID_KI` | `1.5` | integral gain |
| `CUBEAN_PID_KD` | `5.0` | derivative gain |
| `CUBEAN_PID_SAMPLE_MS` | `1000` | recompute interval |
| `CUBEAN_PID_OUTPUT_MIN` / `_MAX` | `0.0` / `100.0` | heater output range (%) |
| `CUBEAN_PID_INTEGRAL_LIMIT` | `100.0` | anti-windup clamp |
| `CUBEAN_PID_SETPOINT_MIN` / `_MAX` | `1.0` / `220.0` | accepted setpoints (°C) |
| `CUBEAN_PID_INPUT_MIN_C` / `_MAX_C` | `-10.0` / `300.0` | plausible readings (°C) |
| `CUBEAN_PID_STALE_TIMEOUT_MS` | `3000` | fail-safe timeout |

Proportional action is on the **measurement** (`P_ON_M`, like the reference) and
the action is `DIRECT` (more heater -> higher temperature). As in `PID_v1`, the
Ki/Kd gains are used per sample with `P_ON_M`; with the default 1 s sample time
this is identical to the usual time-scaled form.

Example override:

```sh
make idf ARGS="build -DCUBEAN_PID_KP=8.0"
```

## Behaviour

- The controller boots in **manual** mode; it only drives the heater after a
  client sends `PID;ON`.
- Manual -> automatic is **bumpless**: the loop seeds the integral term with the
  heat value that is applied at that moment.
- The output is emitted only when the rounded percentage changes.
- `PidLoop` runs only when the ESP32 owns the TX line (full-control mode and a
  successfully started UART). In monitor-only mode the factory panel keeps
  control and the loop is never started.

## Fail-safe

`PidLoop` reads the bridge's cached bean temperature. If the reading is stale
(no roaster frame for `CUBEAN_PID_STALE_TIMEOUT_MS`), non-finite or outside the
plausible window, it:

1. logs `PID fail-safe: ...`,
2. switches the controller back to manual,
3. sends 0 % heat.

The heater therefore never keeps running on a frozen or implausible reading.

## Commands

Handled by `HibeanBridge::handle_pid_command()` (see `docs/hibean_ble.md` for the
ASCII forms):

| Command | Effect |
|---|---|
| `PID;ON` | automatic mode |
| `PID;OFF` | manual mode, heater 0 % |
| `PID;SV;<n>` | setpoint, rejected outside the configured range |
| `PID;KP/<n>`, `PID;KI/<n>`, `PID;KD/<n>` | retune the running controller (negative values ignored) |
| `PID:<heat>;<fan>;<setpoint>` (Artisan) | manual heat/fan plus setpoint |
| `OT1;<n>`, `COOL;<n>`, `OFF`, `ESTOP` | take the heater back to manual control |

## Tests

```sh
make test-pid
```

builds `components/cubean_pid/test_host/pid_tests.cpp` against
`src/cubean_pid.cpp` with the host compiler inside the ESP-IDF container and
runs it (no device, no FreeRTOS). The cases cover sample-time gating, output and
integral clamping, setpoint validation, bumpless hand-over, retuning,
manual/automatic mode and `reset()`.

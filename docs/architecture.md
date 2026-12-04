# Architecture and model

## Scope

WaveLock models the control plane for a wavelength-division multiplexed
microring-resonator link. The default C++ workload uses eight channels; RTL
channel count, tune-word width, and telemetry width are parameters. This is a
behavioral/RTL prototype: it contains no foundry device models, floorplan,
parasitic extraction, physical layout, PDK, or silicon measurements.

## Resonance and thermal coupling

For channel `i`, the simulator computes the resonance error relative to its
lock point from its fabrication mismatch, ambient/local temperature, the
heater's own tuning, and neighbor-heater thermal coupling:

```text
lambda_error[i] = mismatch[i]
                + d_lambda_d_T * (ambient_C[i] + neighbor_heating_C[i])
                + applied_trim_nm[i] - lock_point_nm
heater_power_mW[i] = heater_mW_per_nm2 * heater_command_nm[i]^2
heater_temperature_C[i](t+1) = heater_temperature_C[i](t)
                             + alpha * (coupling_C_per_mW * heater_power_mW[i]
                                        - heater_temperature_C[i](t))
neighbor_heating_C[i] = sum(heater_temperature_C[j], j adjacent to i)
alpha = 1 - exp(-1 / heater_time_constant_cycles)
```

The deterministic workload combines a slow ambient ramp, a repeating
temperature gradient, and traffic bursts. A bounded-feedback controller
uses the average measured error as a global correction and each channel's
residual error as its local correction. Updates smaller than the telemetry
deadband are ignored; accepted changes obey a per-cycle slew bound.
Commanded heater trim follows a first-order thermal response with an
eight-cycle time constant; the heater temperature used for adjacent-ring
coupling follows the same discrete response.
Periodic calibration instead performs a full, idealized, instantaneous trim
search on a fixed timer and pays a modeled scan-energy cost. Static lock uses
the initial trim without further tracking.

## Optical and link metrics

Detuning reduces normalized passband transmission; adjacent-channel detuning
adds modeled leakage to the BER estimate. A burst increases packet demand.
The benchmark accumulates expected packet errors and retransmission energy,
heater energy, delivered-bit energy, lock occupancy, and thermal-budget
events. Results are deterministic and exported by `sim/wavelock_sim.cpp`.
These equations are illustrative system-level assumptions, not a calibrated
device or process model.

The reported `peak_thermal_violation_mw` is the maximum, over simulated
cycles, of the positive excess above the 100 mW global heater-power cap or
the 32 mW per-tile cap. The 1,800-cycle benchmark recorded 0.000000 mW
peak excess and zero violating cycles for each policy.

## RTL timing and safety

Each accepted telemetry vector produces one registered tuning/status response.
The input can be accepted in the same cycle that the prior response is
consumed. When the response is stalled, its valid bit and payload remain
stable. Each tracker classifies its signed error against the lock window and
requests a bounded one-code trim change. Fault/saturation conditions generate
a reallocation request rather than an unbounded tuning command. The arbiter
limits each code step and checks both local tile and aggregate heater-code
budgets before accepting candidate trims.

`WAVELOCK_NUM_CHANNELS` selects the C++ simulator's compile-time channel
count (eight by default); `NUM_CH` is the corresponding RTL parameter.
`tb/wavelock_tb.cpp` exercises convergence, slew limits, lock status,
crosstalk telemetry injection, thermal budget saturation, fault signaling,
and ready/valid backpressure. Assertions are enabled for the Verilator test
and excluded from the Yosys synthesis input. `synth/check.ys` elaborates the
default eight-channel top, runs
structural checks, and runs Yosys coarse synthesis; this is not a
physical implementation or timing/area signoff.

## Known simplifications

The simulator uses discrete cycles, fixed deterministic gradients, a
nearest-neighbor thermal network, analytic passband/BER approximations, and
ideal full-sweep calibration. It does not model a modulator/receiver circuit,
laser noise, a measured thermal impulse response, realistic packet scheduling,
or device/process corners. RTL telemetry is an externally supplied signed
error code rather than an ADC/optical monitor model. Tune codes are abstract
heater requests, not calibrated DAC or power values. Thermal, lock, BER, and
energy results should therefore be read as simulation comparisons only.

## Validation record

Observed C++20 run: 8 channels, 1,800 cycles and 22,320 packets per policy;
CSV: `results/benchmark.csv` (3 data rows). Static lock measured 12.938%
locked uptime, mean BER `4.160989e-7`, and 3.016118 pJ/delivered bit.
Periodic full sweep measured 92.917%, `1.361770e-8`, and 2.788752 pJ/bit.
WaveLock measured 99.993%, `1.852432e-9`, and 2.774410 pJ/bit. Peak heater
power was 47.063776, 47.063776, and 47.821896 mW respectively; peak observed
thermal-budget excess and budget-violation count were zero for all policies.
These are simulated outputs, not device measurements. Verilator and Yosys
were run through standalone WebAssembly distributions because native binaries
were not installed. Verilator 5.055 `-Wall` code generation reported zero
warnings, and its generated RTL model passed the MSVC-built testbench:
10 telemetry transactions, 4 channels, and 15 cycles. Yosys 0.70+188 coarse
synthesis and both `check -assert` passes reported zero problems. Its full
fine/technology mapping pass is not claimed. No physical layout or PDK flow
has been run.

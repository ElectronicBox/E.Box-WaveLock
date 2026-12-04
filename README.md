# E.Box WaveLock

E.Box WaveLock is an RTL and C++ simulation prototype for self-calibrating
thermal-drift and crosstalk control in a WDM microring-resonator interconnect.
The default design has eight wavelength channels. It is not a silicon layout,
foundry-PDK flow, or measured hardware result.

## Architecture

```text
Optical telemetry -> per-channel lock/drift trackers -> thermal/slew arbiter
         ^                                              |
         +--- ring resonators <- micro-heaters <--------+

C++ physical model -> static / periodic-sweep / WaveLock benchmark -> CSV
SystemVerilog RTL   -> Verilator cycle-level testbench
                    -> Yosys elaboration and synthesis checks
```

The RTL takes signed per-channel wavelength-error telemetry, adjusts heater
trim codes by bounded steps, observes tile and global heater budgets, and
raises a reallocation request when a correction cannot safely be applied.
The C++20 benchmark models fabrication mismatch, thermal gradients, adjacent
heater coupling, passband loss, crosstalk, BER, burst traffic, heater power,
and retransmission energy.

## Build and validate

Prerequisites: CMake and a C++20 compiler, Verilator, and Yosys. On Windows,
run these commands from a Visual Studio Developer PowerShell (with Verilator,
Yosys, and their runtime dependencies on `PATH`). Use CMake's Visual Studio
generator when needed.

```powershell
cmake -S sim -B build\sim -G "NMake Makefiles" -DWAVELOCK_NUM_CHANNELS=8
cmake --build build\sim
.\build\sim\wavelock_sim.exe --cycles 1800 --csv results\benchmark.csv

verilator --cc --exe --build --assert -Wall --top-module wavelock_top `
  -DASSERT_ON -GNUM_CH=4 -GTUNE_W=8 -GTELEM_W=12 `
  -GGLOBAL_BUDGET=144 `
  rtl\channel_tracker.sv rtl\thermal_arbiter.sv rtl\wavelock_top.sv `
  tb\wavelock_tb.cpp -CFLAGS "-std=c++20" --Mdir obj_dir
.\obj_dir\Vwavelock_top.exe

yosys -s synth\check.ys
```

Set `-DWAVELOCK_NUM_CHANNELS=N` when configuring CMake to change the simulator
channel count; the RTL uses `-GNUM_CH=N`. The benchmark CSV is a reproducible,
tracked deliverable. Build outputs are ignored. No physical silicon EDA tools,
PDKs, OpenROAD, LibreLane, OpenLane, Magic, Netgen, KLayout, Docker, WSL, or
`PDK_ROOT` are needed.

## Observed validation results

Observed locally with CMake 4.3.1 and MSVC 19.51.36260.0; benchmark command:
`wavelock_sim.exe --cycles 1800 --csv results\benchmark.csv`.

| Policy | Packets/policy | Expected drops | Lock uptime | Mean BER | Energy/bit (pJ) | Heater (mJ) | Peak heater (mW) | Peak budget excess (mW) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Static lock | 22,320 | 398.203 | 12.938% | 4.160989e-7 | 3.016118 | 0.084715 | 47.063776 | 0 |
| Periodic full sweep | 22,320 | 35.105 | 92.917% | 1.361770e-8 | 2.788752 | 0.071408 | 47.063776 | 0 |
| E.Box WaveLock | 22,320 | 10.827 | 99.993% | 1.852432e-9 | 2.774410 | 0.070587 | 47.821896 | 0 |

`peak_thermal_violation_mW` is the maximum per-cycle heater-power excess
above either the 100 mW global budget or a 32 mW tile budget. The CSV records
`0.000000` mW for all three policies.
The CSV contains three policy data rows (four lines including its header).
Thermal-budget violations and peak budget excess were zero for all policies.
The benchmark ran 1,800 cycles and completed with exit code 0. The installed
Visual Studio toolchain built the Verilator-generated controller model; the
Verilator 5.055 WebAssembly frontend completed `-Wall` code generation with
zero warnings, and the 4-channel RTL harness passed 10 transactions in 15
cycles. Yosys 0.70+188 WebAssembly ran the script's coarse synthesis and both
`check -assert` passes (0 problems, exit code 0). A full Yosys fine/technology
mapping pass is not claimed. No physical layout or PDK run has been performed.

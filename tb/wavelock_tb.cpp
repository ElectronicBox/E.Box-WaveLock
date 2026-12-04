#include "Vwavelock_top.h"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

double sc_time_stamp() {
  return 0.0;
}

namespace {

constexpr int channels = 4;
constexpr int tune_width = 8;
constexpr int telemetry_width = 12;
constexpr std::uint32_t tune_mask = (1U << tune_width) - 1U;
constexpr std::uint32_t telemetry_mask = (1U << telemetry_width) - 1U;
std::uint64_t clock_cycles = 0;

std::uint64_t pack_words(const std::array<int, channels>& values,
                         int width, std::uint32_t mask) {
  std::uint64_t packed = 0;
  for (int channel = 0; channel < channels; ++channel) {
    packed |= (static_cast<std::uint64_t>(values[channel]) & mask)
              << (channel * width);
  }
  return packed;
}

int trim_at(const Vwavelock_top& dut, int channel) {
  return static_cast<int>((dut.heater_trim >> (channel * tune_width)) &
                          tune_mask);
}

bool flag_at(std::uint32_t value, int channel) {
  return ((value >> channel) & 1U) != 0;
}

void require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void clock_cycle(Vwavelock_top& dut) {
  dut.clk = 0;
  dut.eval();
  dut.clk = 1;
  dut.eval();
  dut.clk = 0;
  dut.eval();
  ++clock_cycles;
}

void send_telemetry(Vwavelock_top& dut,
                    const std::array<int, channels>& errors,
                    std::uint32_t saturated, std::uint32_t active,
                    std::uint64_t& accepted_cycles) {
  dut.telemetry_valid = 1;
  dut.telemetry_error =
      pack_words(errors, telemetry_width, telemetry_mask);
  dut.telemetry_saturated = saturated;
  dut.channel_active = active;
  dut.tune_ready = 1;
  dut.eval();
  require(dut.telemetry_ready, "telemetry should be ready");
  clock_cycle(dut);
  ++accepted_cycles;
  require(dut.tune_valid, "accepted telemetry must produce a response");
  dut.telemetry_valid = 0;
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Vwavelock_top dut;
  std::uint64_t accepted_cycles = 0;
  try {
    dut.clk = 0;
    dut.rst_n = 0;
    dut.telemetry_valid = 0;
    dut.telemetry_error = 0;
    dut.telemetry_saturated = 0;
    dut.channel_active = 0x0f;
    dut.tune_ready = 1;
    clock_cycle(dut);
    clock_cycle(dut);
    dut.rst_n = 1;
    clock_cycle(dut);

    std::array<int, channels> trims{};
    for (int channel = 0; channel < channels; ++channel) {
      trims[channel] = trim_at(dut, channel);
      require(trims[channel] == 32, "reset trim must equal 32");
    }

    const std::array<int, channels> crosstalk_error{-4, 4, -4, 4};
    send_telemetry(dut, crosstalk_error, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      const int expected = channel % 2 == 0 ? 33 : 31;
      require(trim_at(dut, channel) == expected,
              "crosstalk telemetry must tune channels independently");
    }
    const std::array<int, channels> crosstalk_recovery{4, -4, 4, -4};
    send_telemetry(dut, crosstalk_recovery, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(trim_at(dut, channel) == 32,
              "opposing crosstalk telemetry must restore prior trims");
    }

    const std::array<int, channels> ramp_error{-4, -4, -4, -4};
    send_telemetry(dut, ramp_error, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(trim_at(dut, channel) == 33, "ramp step must increase trim");
    }
    send_telemetry(dut, ramp_error, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(trim_at(dut, channel) == 34, "second ramp step must be bounded");
    }

    const std::array<int, channels> in_window{0, 2, -2, 1};
    send_telemetry(dut, in_window, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(flag_at(dut.locked, channel),
              "in-window telemetry must report locked");
    }

    send_telemetry(dut, ramp_error, 0, 0x0f, accepted_cycles);
    send_telemetry(dut, ramp_error, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(trim_at(dut, channel) == 36,
              "trim should reach the configured global budget");
    }
    send_telemetry(dut, ramp_error, 0, 0x0f, accepted_cycles);
    for (int channel = 0; channel < channels; ++channel) {
      require(trim_at(dut, channel) == 36,
              "global budget must reject additional trim");
      require(flag_at(dut.reallocate_request, channel),
              "global budget rejection must request reallocation");
    }

    const std::array<int, channels> zero_error{0, 0, 0, 0};
    send_telemetry(dut, zero_error, 0x04, 0x0f, accepted_cycles);
    require(flag_at(dut.reallocate_request, 2),
            "saturated channel must request reallocation");
    require(trim_at(dut, 2) == 36,
            "saturated channel must not change its trim");

    dut.telemetry_valid = 1;
    dut.telemetry_error =
        pack_words(ramp_error, telemetry_width, telemetry_mask);
    dut.telemetry_saturated = 0;
    dut.channel_active = 0x0f;
    dut.tune_ready = 0;
    clock_cycle(dut);
    require(dut.tune_valid, "response must remain valid while stalled");
    require(!dut.telemetry_ready, "input must backpressure behind stalled output");
    const std::uint64_t held_trim = dut.heater_trim;
    const std::uint32_t held_locked = dut.locked;
    const std::uint32_t held_reallocate = dut.reallocate_request;
    clock_cycle(dut);
    require(dut.tune_valid && dut.heater_trim == held_trim &&
                dut.locked == held_locked &&
                dut.reallocate_request == held_reallocate,
            "response payload must remain stable during backpressure");

    dut.tune_ready = 1;
    dut.eval();
    require(dut.telemetry_ready,
            "input should be accepted as stalled response is consumed");
    clock_cycle(dut);
    ++accepted_cycles;
    dut.telemetry_valid = 0;
    require(dut.tune_valid, "accepted replacement response must stay valid");

    dut.final();
    std::cout << "PASS transactions=" << accepted_cycles
              << " channels=" << channels
              << " cycles=" << clock_cycles << " crosstalk_injection=PASS"
              << " lock_convergence=PASS"
              << " thermal_budget=PASS fault_reallocation=PASS"
              << " backpressure_stability=PASS\n";
    return EXIT_SUCCESS;
  } catch (const std::exception& exception) {
    dut.final();
    std::cerr << "FAIL after " << accepted_cycles
              << " transactions: " << exception.what() << '\n';
    return EXIT_FAILURE;
  }
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>

namespace {

#ifndef WAVELOCK_NUM_CHANNELS
#define WAVELOCK_NUM_CHANNELS 8
#endif

constexpr std::size_t channel_count = WAVELOCK_NUM_CHANNELS;
constexpr std::uint64_t packet_bits = 4096;
constexpr double d_lambda_d_t_nm_per_c = 0.075;
constexpr double heater_mw_per_nm2 = 20.0;
constexpr double neighbor_c_per_mw = 0.018;
constexpr double heater_thermal_time_constant_cycles = 8.0;
const double heater_thermal_response =
    1.0 - std::exp(-1.0 / heater_thermal_time_constant_cycles);
constexpr double lock_point_nm = 0.55;
constexpr double passband_sigma_nm = 0.055;
constexpr double global_heater_budget_mw = 100.0;
constexpr double tile_heater_budget_mw = 32.0;
constexpr std::size_t tile_size = 4;
constexpr std::size_t tile_count =
    (channel_count + tile_size - 1) / tile_size;
constexpr std::size_t sweep_period_cycles = 120;
constexpr std::size_t simulation_cycles = 1800;
constexpr double tuning_slew_nm_per_cycle = 0.024;
constexpr double telemetry_deadband_nm = 0.003;
constexpr double controller_lock_window_nm = 0.018;
constexpr double unsafe_error_nm = 0.20;
constexpr std::size_t unsafe_recovery_cycles = 8;

enum class Policy { static_lock, periodic_sweep, wavelock };

struct Channel {
  double mismatch_nm = 0.0;
  double heater_trim_nm = 0.0;
  double applied_trim_nm = 0.0;
  double heater_temperature_c = 0.0;
  std::size_t unsafe_cycles = 0;
  bool backpressured = false;
};

struct Metrics {
  std::uint64_t cycles = 0;
  std::uint64_t packets_sent = 0;
  double expected_packet_drops = 0.0;
  std::uint64_t locked_channel_cycles = 0;
  std::uint64_t active_channel_cycles = 0;
  double ber_sum = 0.0;
  std::uint64_t ber_samples = 0;
  double heater_energy_pj = 0.0;
  double serialization_energy_pj = 0.0;
  double retransmission_energy_pj = 0.0;
  double scan_energy_pj = 0.0;
  double peak_global_heater_mw = 0.0;
  double peak_thermal_violation_mw = 0.0;
  std::uint64_t thermal_budget_violations = 0;
  std::uint64_t reallocation_requests = 0;
};

double clamp_value(double value, double low, double high) {
  return std::max(low, std::min(value, high));
}

double ambient_temperature_c(std::size_t channel, std::size_t cycle,
                             bool burst) {
  const double time = static_cast<double>(cycle);
  const double position = static_cast<double>(channel);
  const double gradient = 0.18 * std::sin(time / 83.0 + position * 0.61);
  const double local_gradient = 0.006 * position;
  const double workload_heat = burst ? 0.12 : 0.0;
  return 0.00055 * time + gradient + local_gradient + workload_heat;
}

std::array<double, channel_count> adjacent_heating(
    const std::array<Channel, channel_count>& channels) {
  std::array<double, channel_count> heating{};
  for (std::size_t channel = 0; channel < channel_count; ++channel) {
    double adjacent_temperature = 0.0;
    if (channel > 0) {
      adjacent_temperature +=
          channels[channel - 1].heater_temperature_c;
    }
    if (channel + 1 < channel_count) {
      adjacent_temperature +=
          channels[channel + 1].heater_temperature_c;
    }
    heating[channel] = adjacent_temperature;
  }
  return heating;
}

double heater_power_mw(const Channel& channel) {
  return heater_mw_per_nm2 * channel.heater_trim_nm *
         channel.heater_trim_nm;
}

void advance_heater_thermal_state(
    std::array<Channel, channel_count>& channels) {
  for (Channel& channel : channels) {
    const double target_temperature_c =
        neighbor_c_per_mw * heater_power_mw(channel);
    channel.heater_temperature_c +=
        heater_thermal_response *
        (target_temperature_c - channel.heater_temperature_c);
    channel.applied_trim_nm +=
        heater_thermal_response *
        (channel.heater_trim_nm - channel.applied_trim_nm);
  }
}

double resonance_error_nm(const Channel& channel, double ambient_c,
                          double neighbor_heating_c) {
  return channel.mismatch_nm +
         d_lambda_d_t_nm_per_c * (ambient_c + neighbor_heating_c) +
         channel.applied_trim_nm - lock_point_nm;
}

double channel_ber(double error_nm, double crosstalk_nm) {
  const double normalized_error = error_nm / passband_sigma_nm;
  const double normalized_crosstalk = crosstalk_nm / passband_sigma_nm;
  return std::min(0.25, 1.0e-12 + 4.0e-7 * normalized_error * normalized_error +
                              2.5e-8 * normalized_crosstalk *
                                  normalized_crosstalk);
}

double transmission(double error_nm) {
  const double normalized_error = error_nm / passband_sigma_nm;
  return 1.0 / (1.0 + normalized_error * normalized_error);
}

std::array<Channel, channel_count> initialize_channels() {
  std::array<Channel, channel_count> channels{};
  for (std::size_t channel = 0; channel < channel_count; ++channel) {
    const double position = static_cast<double>(channel);
    channels[channel].mismatch_nm =
        0.035 * std::sin(position * 1.37 + 0.3) +
        0.012 * std::cos(position * 0.71);
    const double ambient = ambient_temperature_c(channel, 0, false);
    channels[channel].heater_trim_nm =
        lock_point_nm - channels[channel].mismatch_nm -
        d_lambda_d_t_nm_per_c * ambient;
    channels[channel].applied_trim_nm =
        channels[channel].heater_trim_nm;
    channels[channel].heater_temperature_c =
        neighbor_c_per_mw * heater_power_mw(channels[channel]);
  }
  return channels;
}

void apply_wavelock(std::array<Channel, channel_count>& channels,
                    const std::array<double, channel_count>& ambient,
                    const std::array<double, channel_count>& heating,
                    std::uint64_t& reallocation_requests) {
  std::array<double, channel_count> errors{};
  double global_error = 0.0;
  for (std::size_t channel = 0; channel < channel_count; ++channel) {
    errors[channel] =
        resonance_error_nm(channels[channel], ambient[channel], heating[channel]);
    global_error += errors[channel];
  }
  global_error /= static_cast<double>(channel_count);

  auto candidates = channels;
  for (std::size_t channel = 0; channel < channel_count; ++channel) {
    if (std::abs(errors[channel]) <= telemetry_deadband_nm) {
      continue;
    }
    const double requested = -errors[channel] - 0.20 * global_error;
    const double adjustment =
        clamp_value(requested, -tuning_slew_nm_per_cycle,
                    tuning_slew_nm_per_cycle);
    candidates[channel].heater_trim_nm =
        clamp_value(channels[channel].heater_trim_nm + adjustment, 0.0, 1.5);
  }

  double candidate_global_power = 0.0;
  std::array<double, tile_count> candidate_tile_power{};
  for (std::size_t channel = 0; channel < channel_count; ++channel) {
    const double power = heater_power_mw(candidates[channel]);
    candidate_global_power += power;
    candidate_tile_power[channel / tile_size] += power;
  }

  if (candidate_global_power > global_heater_budget_mw ||
      std::any_of(candidate_tile_power.begin(), candidate_tile_power.end(),
                  [](double power) { return power > tile_heater_budget_mw; })) {
    ++reallocation_requests;
    for (std::size_t channel = 0; channel < channel_count; ++channel) {
      candidates[channel] = channels[channel];
      channels[channel].backpressured = true;
    }
  } else {
    for (Channel& channel : channels) {
      channel.backpressured = false;
    }
  }
  channels = candidates;
}

Metrics run_policy(Policy policy, std::size_t cycles) {
  auto channels = initialize_channels();
  Metrics metrics{};
  metrics.cycles = cycles;
  constexpr double cycle_duration_us = 1.0;
  constexpr double serializer_pj_per_bit = 2.0;

  for (std::size_t cycle = 0; cycle < cycles; ++cycle) {
    std::array<bool, channel_count> burst{};
    std::array<double, channel_count> ambient{};
    for (std::size_t channel = 0; channel < channel_count; ++channel) {
      burst[channel] = ((cycle / 90 + channel * 3) % 11) < 3;
      ambient[channel] = ambient_temperature_c(channel, cycle, burst[channel]);
    }

    auto heating = adjacent_heating(channels);
    if (policy == Policy::periodic_sweep && cycle > 0 &&
        cycle % sweep_period_cycles == 0) {
      for (std::size_t channel = 0; channel < channel_count; ++channel) {
        channels[channel].heater_trim_nm =
            clamp_value(lock_point_nm - channels[channel].mismatch_nm -
                            d_lambda_d_t_nm_per_c *
                                (ambient[channel] + heating[channel]),
                        0.0, 1.5);
      }
      metrics.scan_energy_pj +=
          static_cast<double>(channel_count) * 120.0;
      heating = adjacent_heating(channels);
    } else if (policy == Policy::wavelock) {
      apply_wavelock(channels, ambient, heating,
                     metrics.reallocation_requests);
    }

    advance_heater_thermal_state(channels);
    heating = adjacent_heating(channels);
    double global_power = 0.0;
    std::array<double, tile_count> tile_power{};
    for (std::size_t channel = 0; channel < channel_count; ++channel) {
      const double power = heater_power_mw(channels[channel]);
      global_power += power;
      tile_power[channel / tile_size] += power;
    }
    metrics.peak_global_heater_mw =
        std::max(metrics.peak_global_heater_mw, global_power);
    double thermal_violation_mw =
        std::max(0.0, global_power - global_heater_budget_mw);
    for (double power : tile_power) {
      thermal_violation_mw =
          std::max(thermal_violation_mw, power - tile_heater_budget_mw);
    }
    metrics.peak_thermal_violation_mw =
        std::max(metrics.peak_thermal_violation_mw, thermal_violation_mw);
    if (global_power > global_heater_budget_mw ||
        std::any_of(tile_power.begin(), tile_power.end(),
                    [](double power) { return power > tile_heater_budget_mw; })) {
      ++metrics.thermal_budget_violations;
    }
    metrics.heater_energy_pj +=
        global_power * cycle_duration_us * 1000.0;

    std::array<double, channel_count> errors{};
    for (std::size_t channel = 0; channel < channel_count; ++channel) {
      errors[channel] =
          resonance_error_nm(channels[channel], ambient[channel], heating[channel]);
    }

    for (std::size_t channel = 0; channel < channel_count; ++channel) {
      Channel& state = channels[channel];
      const double error = errors[channel];
      const double crosstalk_nm =
          d_lambda_d_t_nm_per_c * heating[channel];
      const double ber = channel_ber(error, crosstalk_nm);
      const double optical_transmission = transmission(error);
      metrics.ber_sum += ber;
      ++metrics.ber_samples;
      if (std::abs(error) <= controller_lock_window_nm) {
        ++metrics.locked_channel_cycles;
      }
      ++metrics.active_channel_cycles;

      if (policy == Policy::wavelock &&
          std::abs(error) > unsafe_error_nm) {
        ++state.unsafe_cycles;
      } else {
        state.unsafe_cycles = 0;
      }
      if (policy == Policy::wavelock &&
          state.unsafe_cycles >= unsafe_recovery_cycles) {
        state.backpressured = true;
        ++metrics.reallocation_requests;
        state.unsafe_cycles = 0;
      } else if (policy == Policy::wavelock && state.backpressured) {
        state.backpressured = false;
      }

      const std::uint64_t packet_demand =
          burst[channel] ? 3U : 1U;
      metrics.packets_sent += packet_demand;
      const double loss = clamp_value(
          (1.0 - optical_transmission) * 0.035 +
              crosstalk_nm / passband_sigma_nm * 0.002 +
              ber * static_cast<double>(packet_bits),
          0.0, 0.95);
      const double effective_loss =
          state.backpressured ? 1.0 : loss;
      metrics.expected_packet_drops +=
          static_cast<double>(packet_demand) * effective_loss;
      const double delivered_bit_fraction = 1.0 - effective_loss;
      const double delivered_bits =
          static_cast<double>(packet_demand * packet_bits) *
          delivered_bit_fraction;
      metrics.serialization_energy_pj +=
          static_cast<double>(packet_demand * packet_bits) *
          serializer_pj_per_bit;
      if (delivered_bit_fraction > 0.0) {
        metrics.retransmission_energy_pj +=
            delivered_bits * serializer_pj_per_bit *
            (effective_loss / delivered_bit_fraction);
      }
    }
  }
  return metrics;
}

const char* policy_name(Policy policy) {
  switch (policy) {
    case Policy::static_lock:
      return "static_lock";
    case Policy::periodic_sweep:
      return "periodic_sweep";
    case Policy::wavelock:
      return "E.Box WaveLock";
  }
  throw std::logic_error("unknown policy");
}

double lock_uptime_pct(const Metrics& metrics) {
  return metrics.active_channel_cycles == 0
             ? 0.0
             : 100.0 * static_cast<double>(metrics.locked_channel_cycles) /
                   static_cast<double>(metrics.active_channel_cycles);
}

double mean_ber(const Metrics& metrics) {
  return metrics.ber_samples == 0
             ? 0.0
             : metrics.ber_sum / static_cast<double>(metrics.ber_samples);
}

double energy_pj_per_delivered_bit(const Metrics& metrics) {
  const double bits = static_cast<double>(metrics.packets_sent) *
                      static_cast<double>(packet_bits) -
                      metrics.expected_packet_drops *
                          static_cast<double>(packet_bits);
  return bits <= 0.0
             ? 0.0
             : (metrics.heater_energy_pj +
                metrics.serialization_energy_pj +
                metrics.retransmission_energy_pj + metrics.scan_energy_pj) /
                   bits;
}

void write_metrics(std::ostream& output, Policy policy,
                   const Metrics& metrics) {
  output << policy_name(policy) << ',' << metrics.cycles << ','
         << metrics.packets_sent << ','
         << std::fixed << std::setprecision(3)
         << metrics.expected_packet_drops << ','
         << metrics.locked_channel_cycles << ','
         << lock_uptime_pct(metrics) << ',' << std::scientific
         << std::setprecision(6) << mean_ber(metrics) << ','
         << std::fixed << std::setprecision(6)
         << metrics.heater_energy_pj / 1.0e9 << ','
         << energy_pj_per_delivered_bit(metrics) << ','
         << metrics.peak_global_heater_mw << ','
         << metrics.peak_thermal_violation_mw << ','
         << metrics.thermal_budget_violations << ','
         << metrics.reallocation_requests << '\n';
}

std::size_t parse_cycles(int argc, char** argv, std::filesystem::path& csv_path) {
  std::size_t cycles = simulation_cycles;
  for (int index = 1; index < argc; ++index) {
    const std::string argument(argv[index]);
    if (argument == "--cycles" && index + 1 < argc) {
      const std::string value(argv[++index]);
      std::size_t consumed = 0;
      const unsigned long long parsed = std::stoull(value, &consumed);
      if (consumed != value.size() || parsed == 0 ||
          parsed > 100000000ULL) {
        throw std::invalid_argument(
            "--cycles must be an integer from 1 through 100000000");
      }
      cycles = static_cast<std::size_t>(parsed);
    } else if (argument == "--csv" && index + 1 < argc) {
      csv_path = argv[++index];
    } else {
      throw std::invalid_argument(
          "usage: wavelock_sim [--cycles N] [--csv PATH]");
    }
  }
  return cycles;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::filesystem::path csv_path = "results/benchmark.csv";
    const std::size_t cycles = parse_cycles(argc, argv, csv_path);
    const std::filesystem::path parent = csv_path.parent_path();
    if (!parent.empty()) {
      std::filesystem::create_directories(parent);
    }
    std::ofstream csv(csv_path);
    if (!csv) {
      throw std::runtime_error("cannot open CSV output: " + csv_path.string());
    }

    csv << "policy,cycles,packets_sent,expected_packet_drops,"
           "locked_channel_cycles,lock_uptime_pct,mean_ber,"
           "heater_energy_mJ,energy_pJ_per_delivered_bit,"
           "peak_global_heater_mW,peak_thermal_violation_mW,"
           "thermal_budget_violations,reallocation_requests\n";
    const std::array<Policy, 3> policies{
        Policy::static_lock, Policy::periodic_sweep, Policy::wavelock};
    std::array<Metrics, policies.size()> results{};
    for (std::size_t index = 0; index < policies.size(); ++index) {
      results[index] = run_policy(policies[index], cycles);
      write_metrics(csv, policies[index], results[index]);
    }
    csv.close();
    if (!csv) {
      throw std::runtime_error("failed writing CSV output: " + csv_path.string());
    }

    std::uint64_t total_packets = 0;
    for (const Metrics& metrics : results) {
      total_packets += metrics.packets_sent;
    }
    std::cout << "channels=" << channel_count << " cycles=" << cycles
              << " packets_tested_per_policy=" << results[0].packets_sent
              << " csv_rows=" << results.size()
              << " csv_path=" << csv_path.string() << '\n';
    std::cout << "aggregate_packets_across_policies=" << total_packets << '\n';
    for (std::size_t index = 0; index < policies.size(); ++index) {
      const Metrics& metrics = results[index];
      std::cout << policy_name(policies[index])
                << " lock_uptime_pct=" << std::fixed << std::setprecision(3)
                << lock_uptime_pct(metrics)
                << " mean_ber=" << std::scientific << std::setprecision(6)
                << mean_ber(metrics)
                << " energy_pJ_per_delivered_bit=" << std::fixed
                << std::setprecision(6)
                << energy_pj_per_delivered_bit(metrics)
                << " heater_energy_mJ=" << std::setprecision(6)
                << metrics.heater_energy_pj / 1.0e9
                << " peak_heater_mW=" << metrics.peak_global_heater_mw
                << " peak_thermal_violation_mW="
                << metrics.peak_thermal_violation_mw
                << " thermal_violations="
                << metrics.thermal_budget_violations
                << " reallocations=" << metrics.reallocation_requests << '\n';
    }
    return 0;
  } catch (const std::exception& exception) {
    std::cerr << "error: " << exception.what() << '\n';
    return 1;
  }
}

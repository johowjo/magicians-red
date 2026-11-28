#include "pta/solver.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

std::size_t positive_number(const char *text) {
  const std::string input(text);
  if (input.empty() || !std::all_of(input.begin(), input.end(), [](char c) {
        return c >= '0' && c <= '9';
      }))
    throw std::invalid_argument("expected a positive integer");
  std::size_t used = 0;
  const auto value = std::stoull(input, &used);
  if (used != input.size() || value == 0)
    throw std::invalid_argument("expected a positive integer");
  return value;
}

double median(std::vector<double> &values) {
  std::sort(values.begin(), values.end());
  const auto middle = values.size() / 2;
  return values.size() % 2 ? values[middle]
                           : (values[middle - 1] + values[middle]) / 2;
}

template <typename Solver>
void measure(const char *name, std::size_t threads, const std::string &path,
             const pta::Workload &workload, const pta::Result &expected,
             Solver solve, std::size_t count,
             const pta::HipTiming *phase = nullptr) {
  std::vector<double> parse_times, solve_times, end_to_end_times;
  std::vector<pta::HipTiming> phases;
  parse_times.reserve(count);
  solve_times.reserve(count);
  end_to_end_times.reserve(count);
  auto result = solve(workload);
  std::string error;
  if (!pta::verify_fixed_point(workload, result, &error))
    throw std::runtime_error(std::string(name) + ": " + error);
  if (result.points_to != expected.points_to || result.edges != expected.edges)
    throw std::runtime_error(std::string(name) +
                             ": result differs from CPU reference");

  for (std::size_t trial = 0; trial < count; ++trial) {
    auto start = Clock::now();
    result = solve(workload);
    auto end = Clock::now();
    solve_times.push_back(milliseconds(start, end));
    if (phase)
      phases.push_back(*phase);

    start = Clock::now();
    auto parsed = pta::parse_file(path);
    auto parsed_at = Clock::now();
    result = solve(parsed);
    end = Clock::now();
    parse_times.push_back(milliseconds(start, parsed_at));
    end_to_end_times.push_back(milliseconds(start, end));
  }
  std::cout << name << ',' << threads << ',' << count << ','
            << median(parse_times) << ',' << median(solve_times) << ','
            << median(end_to_end_times) << '\n';
  if (!phases.empty()) {
    auto phase_median = [&phases](auto field) {
      std::vector<double> values;
      values.reserve(phases.size());
      for (const auto &entry : phases)
        values.push_back(static_cast<double>(field(entry)));
      return median(values);
    };
    std::cout << "gpu_phase,repetitions,host_setup_median_ms,"
                 "allocation_median_ms,upload_median_ms,epochs_wall_median_ms,"
                 "download_median_ms,materialize_median_ms,epochs_median,"
                 "kernel_launches_median\n";
    std::cout << "hip_dense," << count << ','
              << phase_median([](const auto &t) { return t.host_setup_ms; })
              << ','
              << phase_median([](const auto &t) { return t.allocation_ms; })
              << ',' << phase_median([](const auto &t) { return t.upload_ms; })
              << ','
              << phase_median([](const auto &t) { return t.epochs_wall_ms; })
              << ','
              << phase_median([](const auto &t) { return t.download_ms; })
              << ','
              << phase_median([](const auto &t) { return t.materialize_ms; })
              << ',' << phase_median([](const auto &t) { return t.epochs; })
              << ','
              << phase_median([](const auto &t) { return t.kernel_launches; })
              << '\n';
  }
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 2 || argc > 4) {
    std::cerr << "usage: pta_bench workload.pta [repetitions] [max_threads]\n";
    return 2;
  }
  try {
    const auto count = argc >= 3 ? positive_number(argv[2]) : 7;
    const auto workload = pta::parse_file(argv[1]);
    const auto expected = pta::solve_reference(workload);
    const auto hardware =
        std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const auto max_threads =
        std::min(argc == 4 ? positive_number(argv[3]) : hardware,
                 std::max<std::size_t>(1, workload.vars));
    std::cout << "solver,threads,repetitions,parse_median_ms,"
                 "solve_from_parsed_median_ms,end_to_end_median_ms\n";
    measure("reference", 1, argv[1], workload, expected, pta::solve_reference,
            count);
    measure("worklist", 1, argv[1], workload, expected, pta::solve_worklist,
            count);

    std::vector<std::size_t> counts{1, 2, 4, max_threads};
    for (auto &threads : counts)
      threads = std::min(threads, max_threads);
    std::sort(counts.begin(), counts.end());
    counts.erase(std::unique(counts.begin(), counts.end()), counts.end());
    for (auto threads : counts) {
      measure(
          "parallel", threads, argv[1], workload, expected,
          [threads](const pta::Workload &w) {
            return pta::solve_parallel(w, threads);
          },
          count);
    }
#ifdef PTA_BENCH_HIP
    pta::HipTiming phase;
    measure(
        "hip_dense", 0, argv[1], workload, expected,
        [&phase](const pta::Workload &w) {
          return pta::solve_hip_dense(w, &phase);
        },
        count, &phase);
    measure("hip_worklist", 0, argv[1], workload, expected,
            [](const pta::Workload &w) { return pta::solve_hip_worklist(w); },
            count);
    measure("hip_worklist_chunk_indexed", 0, argv[1], workload, expected,
            [](const pta::Workload &w) {
              return pta::solve_hip_worklist_chunk_indexed(w);
            },
            count);
#endif
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

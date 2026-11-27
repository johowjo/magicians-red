#include "pta/solver.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

std::size_t repetitions(const char *text) {
  const std::string input(text);
  if (input.empty() ||
      !std::all_of(input.begin(), input.end(),
                   [](char c) { return c >= '0' && c <= '9'; }))
    throw std::invalid_argument("repetitions must be a positive integer");
  std::size_t used = 0;
  const auto value = std::stoull(input, &used);
  if (used != input.size() || value == 0)
    throw std::invalid_argument("repetitions must be a positive integer");
  return value;
}

void measure(const char *name, const std::string &path, const pta::Workload &w,
             pta::Result (*solve)(const pta::Workload &), std::size_t count) {
  std::vector<double> solver_times, end_to_end_times;
  solver_times.reserve(count);
  end_to_end_times.reserve(count);
  // One untimed run warms the process and validates the selected solver.
  auto result = solve(w);
  std::string error;
  if (!pta::verify_fixed_point(w, result, &error))
    throw std::runtime_error(std::string(name) + ": " + error);
  for (std::size_t trial = 0; trial < count; ++trial) {
    auto start = Clock::now();
    result = solve(w);
    auto end = Clock::now();
    solver_times.push_back(milliseconds(start, end));

    start = Clock::now();
    auto parsed = pta::parse_file(path);
    result = solve(parsed);
    end = Clock::now();
    end_to_end_times.push_back(milliseconds(start, end));
  }
  auto median = [](std::vector<double> &values) {
    std::sort(values.begin(), values.end());
    const auto middle = values.size() / 2;
    return values.size() % 2 ? values[middle]
                             : (values[middle - 1] + values[middle]) / 2;
  };
  std::cout << name << ',' << count << ',' << median(solver_times) << ','
            << median(end_to_end_times) << '\n';
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 2 || argc > 3) {
    std::cerr << "usage: pta_bench workload.pta [repetitions]\n";
    return 2;
  }
  try {
    const auto count = argc == 3 ? repetitions(argv[2]) : 7;
    const auto w = pta::parse_file(argv[1]);
    std::cout << "solver,repetitions,solver_median_ms,end_to_end_median_ms\n";
    measure("reference", argv[1], w, pta::solve_reference, count);
    measure("worklist", argv[1], w, pta::solve_worklist, count);
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

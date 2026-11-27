#include "pta/solver.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Batch = std::vector<pta::Workload>;
using Results = std::vector<pta::Result>;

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

double median(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  const auto middle = values.size() / 2;
  return values.size() % 2 ? values[middle]
                           : (values[middle - 1] + values[middle]) / 2;
}

Batch parse_all(const std::vector<std::string> &paths) {
  Batch batch;
  batch.reserve(paths.size());
  for (const auto &path : paths)
    batch.push_back(pta::parse_file(path));
  return batch;
}

template <typename Solver> Results serial(const Batch &batch, Solver solve) {
  Results results;
  results.reserve(batch.size());
  for (const auto &workload : batch)
    results.push_back(solve(workload));
  return results;
}

Results worklist_pool(const Batch &batch, std::size_t threads) {
  Results results(batch.size());
  std::atomic<std::size_t> next{0};
  std::exception_ptr failure;
  std::mutex failure_mutex;
  auto worker = [&] {
    try {
      for (;;) {
        const auto index = next.fetch_add(1, std::memory_order_relaxed);
        if (index >= batch.size())
          return;
        results[index] = pta::solve_worklist(batch[index]);
      }
    } catch (...) {
      std::lock_guard lock(failure_mutex);
      if (!failure)
        failure = std::current_exception();
    }
  };
  std::vector<std::jthread> workers;
  const auto count = std::min(threads, batch.size());
  for (std::size_t i = 1; i < count; ++i)
    workers.emplace_back(worker);
  worker();
  for (auto &thread : workers)
    thread.join();
  if (failure)
    std::rethrow_exception(failure);
  return results;
}

void check_results(const Batch &batch, const Results &expected,
                   const Results &actual, const char *solver) {
  if (actual.size() != batch.size())
    throw std::runtime_error(std::string(solver) + ": wrong result count");
  for (std::size_t i = 0; i < batch.size(); ++i) {
    std::string error;
    if (!pta::verify_fixed_point(batch[i], actual[i], &error))
      throw std::runtime_error(std::string(solver) + " graph " +
                               std::to_string(i) + ": " + error);
    if (actual[i].points_to != expected[i].points_to ||
        actual[i].edges != expected[i].edges)
      throw std::runtime_error(std::string(solver) + " graph " +
                               std::to_string(i) + ": differs from reference");
  }
}

std::size_t facts(const Results &results) {
  std::size_t total = 0;
  for (const auto &result : results)
    for (const auto &points : result.points_to)
      total += points.size();
  return total;
}

template <typename Solver>
void measure(const char *name, std::size_t threads,
             const std::vector<std::string> &paths, const Batch &batch,
             const Results &expected, std::size_t repetitions, Solver solve) {
  check_results(batch, expected, solve(batch), name);
  std::vector<double> solve_times, end_to_end_times;
  solve_times.reserve(repetitions);
  end_to_end_times.reserve(repetitions);
  const auto expected_facts = facts(expected);
  for (std::size_t i = 0; i < repetitions; ++i) {
    auto start = Clock::now();
    auto results = solve(batch);
    auto end = Clock::now();
    if (facts(results) != expected_facts)
      throw std::runtime_error(std::string(name) + ": inconsistent facts");
    solve_times.push_back(milliseconds(start, end));

    start = Clock::now();
    auto parsed = parse_all(paths);
    results = solve(parsed);
    end = Clock::now();
    if (facts(results) != expected_facts)
      throw std::runtime_error(std::string(name) + ": inconsistent facts");
    end_to_end_times.push_back(milliseconds(start, end));
  }
  const double solve_ms = median(solve_times);
  const double end_to_end_ms = median(end_to_end_times);
  std::cout << name << ',' << threads << ',' << paths.size() << ','
            << repetitions << ',' << solve_ms << ',' << end_to_end_ms << ','
            << paths.size() * 1000.0 / solve_ms << ','
            << paths.size() * 1000.0 / end_to_end_ms << '\n';
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 4) {
    std::cerr << "usage: pta_batch_bench REPETITIONS MAX_THREADS "
                 "workload.pta [workload.pta ...]\n";
    return 2;
  }
  try {
    const auto repetitions = positive_number(argv[1]);
    const auto max_threads = positive_number(argv[2]);
    const std::vector<std::string> paths(argv + 3, argv + argc);
    const auto batch = parse_all(paths);
    const auto expected = serial(batch, pta::solve_reference);
    std::cout << "solver,threads,graphs,repetitions,solve_median_ms,"
                 "end_to_end_median_ms,solve_graphs_per_second,"
                 "end_to_end_graphs_per_second\n";
    measure(
        "worklist", 1, paths, batch, expected, repetitions,
        [](const Batch &input) { return serial(input, pta::solve_worklist); });
    std::vector<std::size_t> counts{2, 4, max_threads};
    for (auto &count : counts)
      count = std::min(count, max_threads);
    std::sort(counts.begin(), counts.end());
    counts.erase(std::unique(counts.begin(), counts.end()), counts.end());
    for (const auto count : counts) {
      if (count == 1)
        continue;
      measure(
          "worklist_pool", count, paths, batch, expected, repetitions,
          [count](const Batch &input) { return worklist_pool(input, count); });
    }
    measure("parallel_per_graph", max_threads, paths, batch, expected,
            repetitions, [max_threads](const Batch &input) {
              return serial(input, [max_threads](const pta::Workload &w) {
                return pta::solve_parallel(w, max_threads);
              });
            });
#ifdef PTA_BENCH_HIP
    measure(
        "hip_native_batch", 0, paths, batch, expected, repetitions,
        [](const Batch &input) { return pta::solve_hip_batch_dense(input); });
    measure(
        "hip_active_batch", 0, paths, batch, expected, repetitions,
        [](const Batch &input) { return pta::solve_hip_batch_active(input); });
    measure("hip_host_loop", 0, paths, batch, expected, repetitions,
            [](const Batch &input) {
              return serial(input, [](const pta::Workload &w) {
                return pta::solve_hip_dense(w);
              });
            });
    measure("hip_worklist_host_loop", 0, paths, batch, expected, repetitions,
            [](const Batch &input) {
              return serial(input, [](const pta::Workload &w) {
                return pta::solve_hip_worklist(w);
              });
            });
#endif
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

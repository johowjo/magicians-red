#include "pta/solver.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char **argv) {
  if (argc != 3 && argc != 4) {
    std::cerr << "usage: pta_hip_representation_bench workload.pta repetitions"
                 " [dense|chunk-indexed|compact]\n";
    return 2;
  }
  try {
    const std::size_t repetitions = std::stoull(argv[2]);
    if (repetitions == 0)
      throw std::invalid_argument("repetitions must be positive");
    const auto workload = pta::parse_file(argv[1]);
    const auto expected = pta::solve_worklist(workload);
    using Clock = std::chrono::steady_clock;
    std::vector<int> variants{0, 1, 2};
    if (argc == 4) {
      const std::string requested(argv[3]);
      if (requested == "dense")
        variants = {0};
      else if (requested == "chunk-indexed")
        variants = {1};
      else if (requested == "compact")
        variants = {2};
      else
        throw std::invalid_argument("unknown representation variant");
    }
    std::cout << "variant,median_ms,directory_bytes,"
                 "sampled_peak_pt_storage_bytes\n";
    for (const int variant : variants) {
      auto solve = [&] {
        if (variant == 1)
          return pta::solve_hip_worklist_chunk_indexed(workload);
        if (variant == 2)
          return pta::solve_hip_worklist_compact(workload);
        return pta::solve_hip_worklist(workload);
      };
      // Capture memory on the first invocation. Use one variant per process
      // for comparisons so cached HIP allocations cannot hide its footprint.
      pta::HipWorklistTiming timing;
      if (variant == 0)
        static_cast<void>(pta::solve_hip_worklist(workload, &timing));
      else if (variant == 1)
        static_cast<void>(pta::solve_hip_worklist_chunk_indexed(workload, &timing));
      else
        static_cast<void>(pta::solve_hip_worklist_compact(workload, &timing));
      static_cast<void>(solve()); // Warm the path before latency samples.
      std::vector<double> samples;
      for (std::size_t trial = 0; trial < repetitions; ++trial) {
        const auto start = Clock::now();
        const auto actual = solve();
        const auto end = Clock::now();
        if (actual.points_to != expected.points_to ||
            actual.edges != expected.edges)
          throw std::runtime_error("HIP representation differs from CPU worklist");
        samples.push_back(
            std::chrono::duration<double, std::milli>(end - start).count());
      }
      std::sort(samples.begin(), samples.end());
      const auto middle = repetitions / 2;
      const auto median = repetitions % 2
                              ? samples[middle]
                              : (samples[middle - 1] + samples[middle]) / 2;
      const auto words = (workload.objects + 63) / 64;
      const auto chunks = (words + 3) / 4;
      const auto directory_bytes = variant == 1
                                   ? 3 * workload.vars * chunks *
                                         sizeof(unsigned int)
                                   : variant == 2
                                         ? 4 * workload.vars * chunks *
                                               sizeof(void *)
                                   : 0;
      const char *name = variant == 0 ? "dense_worklist"
                         : variant == 1 ? "chunk_indexed"
                                        : "compact_chunks";
      std::cout << name << ',' << median << ',' << directory_bytes << ','
                << timing.peak_pt_storage_bytes << '\n';
    }
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

#include "pta/solver.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "usage: pta_hip_representation_bench workload.pta repetitions\n";
    return 2;
  }
  try {
    const std::size_t repetitions = std::stoull(argv[2]);
    if (repetitions == 0)
      throw std::invalid_argument("repetitions must be positive");
    const auto workload = pta::parse_file(argv[1]);
    const auto expected = pta::solve_worklist(workload);
    using Clock = std::chrono::steady_clock;
    std::cout << "variant,median_ms,extra_index_bytes\n";
    for (const bool indexed : {false, true}) {
      auto solve = [&] {
        return indexed ? pta::solve_hip_worklist_chunk_indexed(workload)
                       : pta::solve_hip_worklist(workload);
      };
      static_cast<void>(solve()); // Initialize HIP before recording samples.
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
      const auto index_bytes = indexed
                                   ? 3 * workload.vars * chunks *
                                         sizeof(unsigned int)
                                   : 0;
      std::cout << (indexed ? "chunk_indexed" : "dense_worklist") << ','
                << median << ',' << index_bytes << '\n';
    }
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

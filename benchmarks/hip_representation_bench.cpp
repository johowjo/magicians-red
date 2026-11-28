#include "pta/solver.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char **argv) {
  if (argc != 3 && argc != 4 && argc != 6) {
    std::cerr << "usage: pta_hip_representation_bench workload.pta repetitions"
                 " [dense|chunk-indexed|compact|cardinality|occupancy|"
                 "compact-active|cardinality-active|occupancy-active|"
                 "compact-bucketed|cardinality-bucketed|occupancy-bucketed]"
                 " [tiny-limit medium-limit]\n";
    return 2;
  }
  try {
    const std::size_t repetitions = std::stoull(argv[2]);
    if (repetitions == 0)
      throw std::invalid_argument("repetitions must be positive");
    const auto workload = pta::parse_file(argv[1]);
    const auto expected = pta::solve_worklist(workload);
    using Clock = std::chrono::steady_clock;
    std::vector<int> variants{0, 1, 2, 3, 4, 5, 6, 7};
    if (argc >= 4) {
      const std::string requested(argv[3]);
      if (requested == "dense")
        variants = {0};
      else if (requested == "chunk-indexed")
        variants = {1};
      else if (requested == "compact")
        variants = {2};
      else if (requested == "cardinality")
        variants = {3};
      else if (requested == "occupancy")
        variants = {4};
      else if (requested == "compact-active")
        variants = {5};
      else if (requested == "occupancy-active")
        variants = {6};
      else if (requested == "cardinality-active")
        variants = {7};
      else if (requested == "compact-bucketed")
        variants = {8};
      else if (requested == "cardinality-bucketed")
        variants = {9};
      else if (requested == "occupancy-bucketed")
        variants = {10};
      else
        throw std::invalid_argument("unknown representation variant");
    }
    const unsigned int tiny_limit = argc == 6 ? std::stoul(argv[4]) : 32;
    const unsigned int medium_limit = argc == 6 ? std::stoul(argv[5]) : 256;
    if (argc == 5 || argc > 6)
      throw std::invalid_argument("expected both task bucket limits");
    std::cout << "variant,median_ms,directory_bytes,"
                 "sampled_peak_pt_storage_bytes,conversions,"
                 "conversion_bytes,conversion_ms,epochs,setup_ms,"
                 "discovery_ms,active_readback_ms,scheduling_ms,"
                 "tiny_sources,medium_sources,large_sources,"
                 "end_to_end_median_ms,sampled_peak_device_bytes\n";
    for (const int variant : variants) {
      auto solve = [&](const pta::Workload &input,
                       pta::HipWorklistTiming *timing = nullptr) {
        if (variant == 0)
          return pta::solve_hip_worklist(input, timing);
        if (variant == 1)
          return pta::solve_hip_worklist_chunk_indexed(input, timing);
        if (variant == 2)
          return pta::solve_hip_worklist_compact(input, timing);
        if (variant == 3)
          return pta::solve_hip_worklist_adaptive(
              input, pta::HipRepresentationPolicy::cardinality, timing);
        if (variant == 4)
          return pta::solve_hip_worklist_adaptive(
              input, pta::HipRepresentationPolicy::occupancy, timing);
        if (variant == 5)
          return pta::solve_hip_worklist_compact_active(input, timing);
        if (variant == 8)
          return pta::solve_hip_worklist_compact_bucketed(
              input, tiny_limit, medium_limit, timing);
        if (variant == 9 || variant == 10)
          return pta::solve_hip_worklist_adaptive_bucketed(
              input, variant == 9
                  ? pta::HipRepresentationPolicy::cardinality
                  : pta::HipRepresentationPolicy::occupancy,
              tiny_limit, medium_limit, timing);
        return pta::solve_hip_worklist_adaptive_active(
            input, variant == 7
                ? pta::HipRepresentationPolicy::cardinality
                : pta::HipRepresentationPolicy::occupancy, timing);
      };
      // Capture conversion and logical storage on an instrumented invocation;
      // use later uninstrumented invocations for comparable latency samples.
      pta::HipWorklistTiming timing;
      const auto instrumented = solve(workload, &timing);
      if (instrumented.points_to != expected.points_to ||
          instrumented.edges != expected.edges)
        throw std::runtime_error("instrumented HIP result differs from CPU worklist");
      static_cast<void>(solve(workload)); // Warm the path before latency samples.
      std::vector<double> samples, end_to_end_samples;
      for (std::size_t trial = 0; trial < repetitions; ++trial) {
        const auto start = Clock::now();
        const auto actual = solve(workload);
        const auto end = Clock::now();
        if (actual.points_to != expected.points_to ||
            actual.edges != expected.edges)
          throw std::runtime_error("HIP representation differs from CPU worklist");
        samples.push_back(
            std::chrono::duration<double, std::milli>(end - start).count());
        const auto parse_start = Clock::now();
        const auto parsed = pta::parse_file(argv[1]);
        const auto parsed_result = solve(parsed);
        const auto parse_end = Clock::now();
        if (parsed_result.points_to != expected.points_to ||
            parsed_result.edges != expected.edges)
          throw std::runtime_error("parsed HIP result differs from CPU worklist");
        end_to_end_samples.push_back(
            std::chrono::duration<double, std::milli>(parse_end - parse_start)
                .count());
      }
      std::sort(samples.begin(), samples.end());
      std::sort(end_to_end_samples.begin(), end_to_end_samples.end());
      const auto middle = repetitions / 2;
      const auto median = repetitions % 2
                              ? samples[middle]
                              : (samples[middle - 1] + samples[middle]) / 2;
      const auto end_to_end = repetitions % 2
                                  ? end_to_end_samples[middle]
                                  : (end_to_end_samples[middle - 1] +
                                     end_to_end_samples[middle]) / 2;
      const auto words = (workload.objects + 63) / 64;
      const auto chunks = (words + 3) / 4;
      const bool adaptive = variant == 3 || variant == 4 ||
                            variant == 6 || variant == 7 ||
                            variant == 9 || variant == 10;
      const auto directory_bytes = variant == 1
                                   ? 3 * workload.vars * chunks *
                                         sizeof(unsigned int)
                                   : variant >= 2
                                         ? (4 * workload.vars * chunks +
                                            (adaptive ? 3 * workload.vars : 0)) *
                                               sizeof(void *)
                                         : 0;
      const char *name = variant == 0 ? "dense_worklist"
                         : variant == 1 ? "chunk_indexed"
                         : variant == 2 ? "compact_chunks"
                         : variant == 3 ? "adaptive_cardinality"
                         : variant == 4 ? "adaptive_occupancy"
                         : variant == 5 ? "compact_active"
                         : variant == 6 ? "adaptive_occupancy_active"
                         : variant == 7 ? "adaptive_cardinality_active"
                         : variant == 8 ? "compact_bucketed"
                         : variant == 9 ? "adaptive_cardinality_bucketed"
                                        : "adaptive_occupancy_bucketed";
      std::cout << name << ',' << median << ',' << directory_bytes << ','
                << timing.peak_pt_storage_bytes << ','
                << timing.conversions << ',' << timing.conversion_bytes << ','
                << timing.conversion_ms << ',' << timing.epochs << ','
                << timing.setup_ms << ',' << timing.discovery_ms << ','
                << timing.active_readback_ms << ',' << timing.scheduling_ms
                << ',' << timing.bucket_sources[0] << ','
                << timing.bucket_sources[1] << ','
                << timing.bucket_sources[2] << ',' << end_to_end << ','
                << timing.peak_device_bytes << '\n';
    }
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

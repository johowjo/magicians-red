#include "pta/solver.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char **argv) {
  if (argc < 2 || argc > 3 ||
      (argc == 3 && std::string(argv[2]) != "chunk-indexed")) {
    std::cerr << "usage: pta_hip_worklist_profile workload.pta [chunk-indexed]\n";
    return 2;
  }
  try {
    const auto workload = pta::parse_file(argv[1]);
    const bool chunk_indexed = argc == 3;
    auto solve = [&](pta::HipWorklistTiming *timing = nullptr) {
      return chunk_indexed
                 ? pta::solve_hip_worklist_chunk_indexed(workload, timing)
                 : pta::solve_hip_worklist(workload, timing);
    };
    // Keep HIP context initialization out of the phase breakdown.
    static_cast<void>(solve());
    pta::HipWorklistTiming timing;
    const auto result = solve(&timing);
    std::string error;
    if (!pta::verify_fixed_point(workload, result, &error))
      throw std::runtime_error(error);
    std::cout << "phase,milliseconds\n"
              << "setup," << timing.setup_ms << '\n'
              << "allocation," << timing.allocation_ms << '\n'
              << "upload," << timing.upload_ms << '\n'
              << "prepare," << timing.prepare_ms << '\n'
              << "discovery," << timing.discovery_ms << '\n'
              << "propagation," << timing.propagation_ms << '\n'
              << "delta," << timing.delta_ms << '\n'
              << "active_readback," << timing.active_readback_ms << '\n'
              << "download," << timing.download_ms << '\n'
              << "materialize," << timing.materialize_ms << '\n'
              << "epochs," << timing.epochs << '\n';
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

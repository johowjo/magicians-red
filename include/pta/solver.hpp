#pragma once

#include "pta/constraints.hpp"
#include <set>
#include <vector>

namespace pta {
struct Result {
  std::vector<std::set<Object>> points_to;
  std::vector<std::set<Node>> edges;
};

// Deliberately simple deterministic CPU correctness oracle.
Result solve_reference(const Workload &workload);
// Dense bitset, delta-worklist CPU baseline. Returns the same semantic result
// and induced edges as the reference solver.
Result solve_worklist(const Workload &workload);
// Sparse-delta, destination-owned multicore CPU baseline. threads=0 selects
// the hardware concurrency reported by the standard library.
Result solve_parallel(const Workload &workload, std::size_t threads = 0);
// Correctness-first, bulk-synchronous dense HIP baseline. Available when the
// project is built with a HIP compiler and linked with pta_hip.
struct HipTiming {
  double host_setup_ms = 0;
  double allocation_ms = 0;
  double upload_ms = 0;
  double epochs_wall_ms = 0;
  double download_ms = 0;
  double materialize_ms = 0;
  std::size_t epochs = 0;
  std::size_t kernel_launches = 0;
};
Result solve_hip_dense(const Workload &workload, HipTiming *timing = nullptr);
// Source-delta HIP worklist baseline with dynamic edge discovery.
Result solve_hip_worklist(const Workload &workload);
// Processes independent graphs in shared HIP launches; preserves input order.
std::vector<Result> solve_hip_batch_dense(const std::vector<Workload> &batch);
// Removes graphs from later HIP launches after their individual fixed points.
std::vector<Result> solve_hip_batch_active(const std::vector<Workload> &batch);
// Re-derives indirect edges from the result and checks every rule
// independently.
bool verify_fixed_point(const Workload &workload, const Result &result,
                        std::string *error = nullptr);
} // namespace pta

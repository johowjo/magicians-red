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
struct HipWorklistTiming {
  double setup_ms = 0, allocation_ms = 0, upload_ms = 0;
  double prepare_ms = 0, discovery_ms = 0, propagation_ms = 0;
  double delta_ms = 0, active_readback_ms = 0;
  double scheduling_ms = 0;
  double conversion_ms = 0;
  double download_ms = 0, materialize_ms = 0;
  std::size_t epochs = 0;
  std::size_t conversions = 0, conversion_bytes = 0;
  std::size_t bucket_sources[3] = {0, 0, 0};
  // Sampled HIP free-memory delta from entry to the solver. Includes graph
  // buffers, set storage, allocator reservations, and output staging.
  std::size_t peak_device_bytes = 0;
  // Peak logical points-to storage at sampled kernel boundaries. For compact
  // chunks, counts live 32-byte payloads, directories, and output staging;
  // excludes device-heap allocator overhead and shared graph buffers.
  std::size_t peak_pt_storage_bytes = 0;
};
// Timing mode synchronizes after each device phase for diagnosis; use the
// uninstrumented call for performance comparisons.
Result solve_hip_worklist(const Workload &workload);
Result solve_hip_worklist(const Workload &workload, HipWorklistTiming *timing);
// Same dense bitsets and source scheduling, with a per-set occupied-chunk index
// used to skip empty 256-bit chunks during propagation and edge backfill.
Result solve_hip_worklist_chunk_indexed(const Workload &workload,
                                       HipWorklistTiming *timing = nullptr);
// Fixed on-demand 256-bit chunks. Chunk allocation occurs in device kernels;
// no dense points-to matrix is retained on the device during solving.
Result solve_hip_worklist_compact(const Workload &workload,
                                 HipWorklistTiming *timing = nullptr);
// Indirect constraints are indexed by pointer source. Discovery visits only
// active source nodes and the objects in their delta sets.
Result solve_hip_worklist_compact_active(
    const Workload &workload, HipWorklistTiming *timing = nullptr);
// Classify active propagation sources each epoch by fan-out times occupied
// delta chunks, then use 32/64/256-thread blocks for tiny/medium/large work.
Result solve_hip_worklist_compact_bucketed(
    const Workload &workload, unsigned int tiny_limit = 32,
    unsigned int medium_limit = 256, HipWorklistTiming *timing = nullptr);
enum class HipRepresentationPolicy { cardinality, occupancy };
// Per-node current and delta sets convert between compact chunks and dense
// rows at synchronized epoch boundaries. Pending sets remain compact.
Result solve_hip_worklist_adaptive(
    const Workload &workload, HipRepresentationPolicy policy,
    HipWorklistTiming *timing = nullptr);
Result solve_hip_worklist_adaptive_active(
    const Workload &workload, HipRepresentationPolicy policy,
    HipWorklistTiming *timing = nullptr);
Result solve_hip_worklist_adaptive_bucketed(
    const Workload &workload, HipRepresentationPolicy policy,
    unsigned int tiny_limit = 32, unsigned int medium_limit = 256,
    HipWorklistTiming *timing = nullptr);
// Processes independent graphs in shared HIP launches; preserves input order.
std::vector<Result> solve_hip_batch_dense(const std::vector<Workload> &batch);
// Removes graphs from later HIP launches after their individual fixed points.
std::vector<Result> solve_hip_batch_active(const std::vector<Workload> &batch);
// Re-derives indirect edges from the result and checks every rule
// independently.
bool verify_fixed_point(const Workload &workload, const Result &result,
                        std::string *error = nullptr);
} // namespace pta

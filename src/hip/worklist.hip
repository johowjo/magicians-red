#include "pta/solver.hpp"

#include <hip/hip_runtime.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pta {
namespace {
using Word = unsigned long long;
using Clock = std::chrono::steady_clock;
constexpr std::size_t block_size = 256;

double elapsed_ms(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start)
      .count();
}

void check(hipError_t status, const char *operation) {
  if (status != hipSuccess)
    throw std::runtime_error(std::string(operation) + ": " +
                             hipGetErrorString(status));
}

std::size_t product(std::size_t a, std::size_t b) {
  if (b != 0 && a > std::numeric_limits<std::size_t>::max() / b)
    throw std::overflow_error("HIP worklist dimensions overflow");
  return a * b;
}

std::size_t sum(std::size_t a, std::size_t b) {
  if (a > std::numeric_limits<std::size_t>::max() - b)
    throw std::overflow_error("HIP worklist dimensions overflow");
  return a + b;
}

std::size_t hash_capacity(std::size_t possible_edges) {
  if (possible_edges == 0)
    return 0;
  const auto minimum = product(possible_edges, 2);
  std::size_t capacity = 1;
  while (capacity < minimum)
    capacity = product(capacity, 2);
  return capacity;
}

dim3 grid_for(std::size_t tasks) {
  const auto blocks = tasks / block_size + (tasks % block_size != 0);
  if (blocks > std::numeric_limits<unsigned int>::max())
    throw std::overflow_error("HIP worklist launch grid is too large");
  return dim3(static_cast<unsigned int>(blocks));
}

template <typename T> struct DeviceBuffer {
  T *ptr = nullptr;
  explicit DeviceBuffer(std::size_t count) {
    if (count != 0)
      check(hipMalloc(&ptr, product(count, sizeof(T))), "hipMalloc");
  }
  DeviceBuffer(const DeviceBuffer &) = delete;
  DeviceBuffer &operator=(const DeviceBuffer &) = delete;
  ~DeviceBuffer() {
    if (ptr)
      static_cast<void>(hipFree(ptr));
  }
  void upload(const T *source, std::size_t count) {
    if (count != 0)
      check(hipMemcpy(ptr, source, product(count, sizeof(T)),
                      hipMemcpyHostToDevice),
            "hipMemcpy host to device");
  }
  void download(T *destination, std::size_t count) const {
    if (count != 0)
      check(hipMemcpy(destination, ptr, product(count, sizeof(T)),
                      hipMemcpyDeviceToHost),
            "hipMemcpy device to host");
  }
};

__global__ void discover_edges(const Pair *pairs, std::size_t task_count,
                               bool is_load, const Node *locations,
                               std::size_t objects, std::size_t vars,
                               std::size_t words, const Word *current,
                               const Word *delta, Word *next,
                               const Node *static_offsets,
                               const Node *static_outgoing,
                               const Node *dynamic_offsets,
                               Node *dynamic_outgoing,
                               unsigned int *dynamic_degree,
                               const Node *hash_offsets,
                               const Node *hash_capacity,
                               Word *hash_slots) {
  const auto task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= task_count)
    return;
  const Pair pair = pairs[task / objects];
  const Object object = task % objects;
  const Word bit = Word{1} << (object % 64);
  if ((delta[pair.first * words + object / 64] & bit) == 0)
    return;
  const Node source = is_load ? locations[object] : pair.second;
  const Node destination = is_load ? pair.second : locations[object];
  // Static edges are sorted by destination within each source's CSR slice.
  auto first = static_offsets[source], last = static_offsets[source + 1];
  while (first < last) {
    const auto middle = first + (last - first) / 2;
    if (static_outgoing[middle] < destination)
      first = middle + 1;
    else
      last = middle;
  }
  if (first < static_offsets[source + 1] &&
      static_outgoing[first] == destination)
    return;
  const auto capacity = hash_capacity[source];
  const auto start = hash_offsets[source];
  const Word key = static_cast<Word>(destination);
  auto slot = (key * 11400714819323198485ULL) & (capacity - 1);
  for (;;) {
    const Word old = atomicCAS(hash_slots + start + slot,
                               static_cast<Word>(vars), key);
    if (old == key)
      return;
    if (old == static_cast<Word>(vars))
      break;
    slot = (slot + 1) & (capacity - 1);
  }
  const auto edge_slot = atomicAdd(dynamic_degree + source, 1U);
  dynamic_outgoing[dynamic_offsets[source] + edge_slot] = destination;
  // A newly discovered edge needs facts that arrived before this epoch.
  for (std::size_t word = 0; word < words; ++word) {
    const Word bits = current[source * words + word];
    if (bits != 0)
      atomicOr(next + destination * words + word, bits);
  }
}

// One block owns each active source; its lanes cover outgoing edges and words.
__global__ void propagate_active(const Node *active, std::size_t words,
                                 const Word *delta,
                                 const Node *static_offsets,
                                 const Node *static_outgoing,
                                 const Node *dynamic_offsets,
                                 const Node *dynamic_outgoing,
                                 const unsigned int *dynamic_degree,
                                 Word *next) {
  const Node source = active[blockIdx.x];
  const auto static_degree = static_offsets[source + 1] - static_offsets[source];
  const auto tasks = (static_degree + dynamic_degree[source]) * words;
  for (std::size_t task = threadIdx.x; task < tasks; task += blockDim.x) {
    const auto edge = task / words;
    const auto word = task % words;
    const Word bits = delta[source * words + word];
    if (bits == 0)
      continue;
    const Node destination = edge < static_degree
                                 ? static_outgoing[static_offsets[source] + edge]
                                 : dynamic_outgoing[dynamic_offsets[source] +
                                                    edge - static_degree];
    atomicOr(next + destination * words + word, bits);
  }
}

__global__ void find_delta(std::size_t tasks, std::size_t words,
                           Word *current, Word *pending,
                           Word *next_delta, unsigned int *active_flags,
                           Node *next_active, unsigned int *next_count) {
  const auto task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= tasks)
    return;
  const Word added = pending[task] & ~current[task];
  // One thread owns this word. Clear contributions while merging so the next
  // epoch needs no full-matrix copy or separate buffer clear.
  current[task] |= added;
  pending[task] = 0;
  next_delta[task] = added;
  if (added != 0 &&
      atomicCAS(active_flags + task / words, 0U, 1U) == 0U) {
    // Several changed words may belong to the same destination node.
    const auto slot = atomicAdd(next_count, 1U);
    next_active[slot] = task / words;
  }
}
} // namespace

Result solve_hip_worklist(const Workload &w) {
  return solve_hip_worklist(w, nullptr);
}

Result solve_hip_worklist(const Workload &w, HipWorklistTiming *timing) {
  if (timing)
    *timing = {};
  auto phase_start = Clock::now();
  auto phase = [&](double &field, bool synchronize = false) {
    if (!timing)
      return;
    if (synchronize)
      check(hipDeviceSynchronize(), "synchronize worklist phase");
    field += elapsed_ms(phase_start);
    phase_start = Clock::now();
  };
  Result result{std::vector<std::set<Object>>(w.vars),
                std::vector<std::set<Node>>(w.vars)};
  if (w.vars == 0)
    return result;
  const auto words = w.objects / 64 + (w.objects % 64 != 0);
  const auto point_count = product(w.vars, words);
  std::vector<Word> points(point_count, 0);
  std::vector<Pair> static_edges = w.copy;
  std::sort(static_edges.begin(), static_edges.end(),
            [](const Pair &a, const Pair &b) {
              return a.first < b.first ||
                     (a.first == b.first && a.second < b.second);
            });
  static_edges.erase(std::unique(static_edges.begin(), static_edges.end(),
                                 [](const Pair &a, const Pair &b) {
                                   return a.first == b.first &&
                                          a.second == b.second;
                                 }),
                     static_edges.end());
  std::vector<Node> static_offsets(w.vars + 1, 0);
  for (const auto pair : static_edges)
    ++static_offsets[pair.first + 1];
  for (Node source = 0; source < w.vars; ++source)
    static_offsets[source + 1] += static_offsets[source];
  std::vector<Node> static_outgoing;
  static_outgoing.reserve(static_edges.size());
  for (const auto pair : static_edges)
    static_outgoing.push_back(pair.second);

  // Reserve from load/store discovery potential, capped at vars per source,
  // instead of allocating a vars-by-vars edge array for every workload.
  std::vector<Node> possible(w.vars, 0);
  for (const auto location : w.locations)
    possible[location] += std::min(w.vars - possible[location], w.load.size());
  for (const auto pair : w.store)
    possible[pair.second] +=
        std::min(w.vars - possible[pair.second], w.objects);
  std::vector<Node> dynamic_offsets(w.vars + 1, 0);
  std::vector<Node> hash_offsets(w.vars + 1, 0), hash_capacities(w.vars, 0);
  for (Node source = 0; source < w.vars; ++source) {
    if (possible[source] > std::numeric_limits<unsigned int>::max())
      throw std::overflow_error("HIP dynamic edge degree is too large");
    dynamic_offsets[source + 1] = sum(dynamic_offsets[source], possible[source]);
    hash_capacities[source] = hash_capacity(possible[source]);
    hash_offsets[source + 1] = sum(hash_offsets[source], hash_capacities[source]);
  }
  std::vector<Word> hash_slots(hash_offsets.back(), static_cast<Word>(w.vars));
  std::vector<unsigned char> seeded(w.vars, 0);
  std::vector<Node> active;
  for (const auto pair : w.addr) {
    points[pair.first * words + pair.second / 64] |= Word{1}
                                                     << (pair.second % 64);
    seeded[pair.first] = 1;
  }
  for (Node source = 0; source < w.vars; ++source)
    if (seeded[source])
      active.push_back(source);
  if (active.empty()) {
    for (const auto pair : static_edges)
      result.edges[pair.first].insert(pair.second);
    return result;
  }
  if (w.vars > std::numeric_limits<unsigned int>::max())
    throw std::overflow_error("HIP active-source count is too large");
  if (timing)
    phase(timing->setup_ms);

  DeviceBuffer<Word> buffer_a(point_count), buffer_b(point_count);
  DeviceBuffer<Word> delta_a(point_count), delta_b(point_count);
  DeviceBuffer<unsigned int> dynamic_degree(w.vars), active_flags(w.vars),
      device_next_count(1);
  DeviceBuffer<Node> device_static_offsets(static_offsets.size()),
      device_static_outgoing(static_outgoing.size()),
      device_dynamic_offsets(dynamic_offsets.size()),
      device_dynamic_outgoing(dynamic_offsets.back()),
      device_hash_offsets(hash_offsets.size()),
      device_hash_capacities(hash_capacities.size()),
      device_active_a(w.vars), device_active_b(w.vars),
      device_locations(w.objects);
  DeviceBuffer<Word> device_hash_slots(hash_slots.size());
  DeviceBuffer<Pair> device_loads(w.load.size()), device_stores(w.store.size());
  if (timing)
    phase(timing->allocation_ms);
  buffer_a.upload(points.data(), point_count);
  delta_a.upload(points.data(), point_count);
  check(hipMemset(buffer_b.ptr, 0, product(point_count, sizeof(Word))),
        "clear pending points-to updates");
  check(hipMemset(dynamic_degree.ptr, 0, product(w.vars, sizeof(unsigned int))),
        "clear dynamic edge degrees");
  device_static_offsets.upload(static_offsets.data(), static_offsets.size());
  device_static_outgoing.upload(static_outgoing.data(), static_outgoing.size());
  device_dynamic_offsets.upload(dynamic_offsets.data(), dynamic_offsets.size());
  device_hash_offsets.upload(hash_offsets.data(), hash_offsets.size());
  device_hash_capacities.upload(hash_capacities.data(), hash_capacities.size());
  device_hash_slots.upload(hash_slots.data(), hash_slots.size());
  device_locations.upload(w.locations.data(), w.objects);
  device_loads.upload(w.load.data(), w.load.size());
  device_stores.upload(w.store.data(), w.store.size());
  device_active_a.upload(active.data(), active.size());
  if (timing)
    phase(timing->upload_ms);
  Word *current = buffer_a.ptr, *pending = buffer_b.ptr;
  Word *delta = delta_a.ptr, *next_delta = delta_b.ptr;
  Node *active_nodes = device_active_a.ptr, *next_active = device_active_b.ptr;
  std::size_t active_count = active.size();
  unsigned int next_count = 0;

  while (active_count != 0) {
    if (timing)
      ++timing->epochs;
    check(hipMemset(active_flags.ptr, 0, product(w.vars, sizeof(unsigned int))),
          "clear worklist active flags");
    check(hipMemset(device_next_count.ptr, 0, sizeof(unsigned int)),
          "clear next active count");
    if (timing)
      phase(timing->prepare_ms, true);
    if (!w.load.empty()) {
      const auto tasks = product(w.load.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_loads.ptr, tasks, true, device_locations.ptr,
                         w.objects, w.vars, words, current, delta, pending,
                         device_static_offsets.ptr, device_static_outgoing.ptr,
                         device_dynamic_offsets.ptr, device_dynamic_outgoing.ptr,
                         dynamic_degree.ptr, device_hash_offsets.ptr,
                         device_hash_capacities.ptr, device_hash_slots.ptr);
      check(hipGetLastError(), "launch worklist load discovery");
    }
    if (!w.store.empty()) {
      const auto tasks = product(w.store.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_stores.ptr, tasks, false,
                         device_locations.ptr, w.objects, w.vars, words,
                         current, delta, pending, device_static_offsets.ptr,
                         device_static_outgoing.ptr, device_dynamic_offsets.ptr,
                         device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                         device_hash_offsets.ptr, device_hash_capacities.ptr,
                         device_hash_slots.ptr);
      check(hipGetLastError(), "launch worklist store discovery");
    }
    if (timing)
      phase(timing->discovery_ms, true);
    hipLaunchKernelGGL(propagate_active, dim3(active_count), dim3(block_size),
                       0, 0, active_nodes, words, delta,
                       device_static_offsets.ptr, device_static_outgoing.ptr,
                       device_dynamic_offsets.ptr, device_dynamic_outgoing.ptr,
                       dynamic_degree.ptr, pending);
    check(hipGetLastError(), "launch worklist propagation");
    if (timing)
      phase(timing->propagation_ms, true);
    hipLaunchKernelGGL(find_delta, grid_for(point_count), dim3(block_size), 0,
                       0, point_count, words, current, pending, next_delta,
                       active_flags.ptr, next_active, device_next_count.ptr);
    check(hipGetLastError(), "launch worklist delta detection");
    if (timing)
      phase(timing->delta_ms, true);
    device_next_count.download(&next_count, 1);
    if (timing)
      phase(timing->active_readback_ms);
    if (next_count == 0)
      break;
    active_count = next_count;
    std::swap(active_nodes, next_active);
    std::swap(delta, next_delta);
  }

  check(hipMemcpy(points.data(), current, product(point_count, sizeof(Word)),
                  hipMemcpyDeviceToHost),
        "download worklist points-to sets");
  std::vector<unsigned int> host_dynamic_degree(w.vars);
  std::vector<Node> host_dynamic_outgoing(dynamic_offsets.back());
  dynamic_degree.download(host_dynamic_degree.data(), w.vars);
  device_dynamic_outgoing.download(host_dynamic_outgoing.data(),
                                   host_dynamic_outgoing.size());
  if (timing)
    phase(timing->download_ms);
  for (const auto pair : static_edges)
    result.edges[pair.first].insert(pair.second);
  for (Node source = 0; source < w.vars; ++source) {
    for (std::size_t edge = 0; edge < host_dynamic_degree[source]; ++edge)
      result.edges[source].insert(
          host_dynamic_outgoing[dynamic_offsets[source] + edge]);
    for (std::size_t word = 0; word < words; ++word) {
      Word bits = points[source * words + word];
      while (bits != 0) {
        result.points_to[source].insert(word * 64 + std::countr_zero(bits));
        bits &= bits - 1;
      }
    }
  }
  if (timing)
    phase(timing->materialize_ms);
  return result;
}
} // namespace pta

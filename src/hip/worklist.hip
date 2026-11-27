#include "pta/solver.hpp"

#include <hip/hip_runtime.h>

#include <bit>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pta {
namespace {
using Word = unsigned long long;
constexpr std::size_t block_size = 256;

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
                               unsigned int *matrix, Node *outgoing,
                               unsigned int *degree) {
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
  if (atomicCAS(matrix + source * vars + destination, 0U, 1U) != 0)
    return;
  const auto slot = atomicAdd(degree + source, 1U);
  outgoing[source * vars + slot] = destination;
  // A newly discovered edge needs facts that arrived before this epoch.
  for (std::size_t word = 0; word < words; ++word) {
    const Word bits = current[source * words + word];
    if (bits != 0)
      atomicOr(next + destination * words + word, bits);
  }
}

// One block owns each active source; its lanes cover outgoing edges and words.
__global__ void propagate_active(const Node *active, std::size_t vars,
                                 std::size_t words, const Word *delta,
                                 const Node *outgoing,
                                 const unsigned int *degree, Word *next) {
  const Node source = active[blockIdx.x];
  const auto tasks = static_cast<std::size_t>(degree[source]) * words;
  for (std::size_t task = threadIdx.x; task < tasks; task += blockDim.x) {
    const auto edge = task / words;
    const auto word = task % words;
    const Word bits = delta[source * words + word];
    if (bits == 0)
      continue;
    const Node destination = outgoing[source * vars + edge];
    atomicOr(next + destination * words + word, bits);
  }
}

__global__ void find_delta(std::size_t tasks, std::size_t words,
                           const Word *current, const Word *next,
                           Word *next_delta, unsigned int *active_flags) {
  const auto task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= tasks)
    return;
  const Word added = next[task] & ~current[task];
  next_delta[task] = added;
  if (added != 0)
    atomicExch(active_flags + task / words, 1U);
}
} // namespace

Result solve_hip_worklist(const Workload &w) {
  Result result{std::vector<std::set<Object>>(w.vars),
                std::vector<std::set<Node>>(w.vars)};
  if (w.vars == 0)
    return result;
  const auto words = w.objects / 64 + (w.objects % 64 != 0);
  const auto point_count = product(w.vars, words);
  const auto edge_count = product(w.vars, w.vars);
  std::vector<Word> points(point_count, 0);
  std::vector<unsigned int> matrix(edge_count, 0), degree(w.vars, 0);
  std::vector<Node> outgoing(edge_count, 0);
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
  for (const auto pair : w.copy) {
    const auto index = pair.first * w.vars + pair.second;
    if (matrix[index] == 0) {
      matrix[index] = 1;
      outgoing[pair.first * w.vars + degree[pair.first]++] = pair.second;
    }
  }
  if (active.empty()) {
    for (Node source = 0; source < w.vars; ++source)
      for (Node destination = 0; destination < w.vars; ++destination)
        if (matrix[source * w.vars + destination] != 0)
          result.edges[source].insert(destination);
    return result;
  }

  DeviceBuffer<Word> buffer_a(point_count), buffer_b(point_count);
  DeviceBuffer<Word> delta_a(point_count), delta_b(point_count);
  DeviceBuffer<unsigned int> device_matrix(edge_count), device_degree(w.vars),
      active_flags(w.vars);
  DeviceBuffer<Node> device_outgoing(edge_count), device_active(w.vars),
      device_locations(w.objects);
  DeviceBuffer<Pair> device_loads(w.load.size()), device_stores(w.store.size());
  buffer_a.upload(points.data(), point_count);
  delta_a.upload(points.data(), point_count);
  device_matrix.upload(matrix.data(), edge_count);
  device_degree.upload(degree.data(), w.vars);
  device_outgoing.upload(outgoing.data(), edge_count);
  device_locations.upload(w.locations.data(), w.objects);
  device_loads.upload(w.load.data(), w.load.size());
  device_stores.upload(w.store.data(), w.store.size());
  Word *current = buffer_a.ptr, *next = buffer_b.ptr;
  Word *delta = delta_a.ptr, *next_delta = delta_b.ptr;
  std::vector<unsigned int> host_flags(w.vars);

  while (!active.empty()) {
    if (active.size() > std::numeric_limits<unsigned int>::max())
      throw std::overflow_error("HIP active-source grid is too large");
    device_active.upload(active.data(), active.size());
    check(hipMemcpy(next, current, product(point_count, sizeof(Word)),
                    hipMemcpyDeviceToDevice),
          "copy worklist points-to epoch");
    check(hipMemset(active_flags.ptr, 0, product(w.vars, sizeof(unsigned int))),
          "clear worklist active flags");
    if (!w.load.empty()) {
      const auto tasks = product(w.load.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_loads.ptr, tasks, true, device_locations.ptr,
                         w.objects, w.vars, words, current, delta, next,
                         device_matrix.ptr, device_outgoing.ptr,
                         device_degree.ptr);
      check(hipGetLastError(), "launch worklist load discovery");
    }
    if (!w.store.empty()) {
      const auto tasks = product(w.store.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_stores.ptr, tasks, false,
                         device_locations.ptr, w.objects, w.vars, words,
                         current, delta, next, device_matrix.ptr,
                         device_outgoing.ptr, device_degree.ptr);
      check(hipGetLastError(), "launch worklist store discovery");
    }
    hipLaunchKernelGGL(propagate_active, dim3(active.size()), dim3(block_size),
                       0, 0, device_active.ptr, w.vars, words, delta,
                       device_outgoing.ptr, device_degree.ptr, next);
    check(hipGetLastError(), "launch worklist propagation");
    hipLaunchKernelGGL(find_delta, grid_for(point_count), dim3(block_size), 0,
                       0, point_count, words, current, next, next_delta,
                       active_flags.ptr);
    check(hipGetLastError(), "launch worklist delta detection");
    active_flags.download(host_flags.data(), w.vars);
    active.clear();
    for (Node node = 0; node < w.vars; ++node)
      if (host_flags[node] != 0)
        active.push_back(node);
    if (active.empty())
      break;
    std::swap(current, next);
    std::swap(delta, next_delta);
  }

  check(hipMemcpy(points.data(), current, product(point_count, sizeof(Word)),
                  hipMemcpyDeviceToHost),
        "download worklist points-to sets");
  device_matrix.download(matrix.data(), edge_count);
  for (Node source = 0; source < w.vars; ++source) {
    for (Node destination = 0; destination < w.vars; ++destination)
      if (matrix[source * w.vars + destination] != 0)
        result.edges[source].insert(destination);
    for (std::size_t word = 0; word < words; ++word) {
      Word bits = points[source * words + word];
      while (bits != 0) {
        result.points_to[source].insert(word * 64 + std::countr_zero(bits));
        bits &= bits - 1;
      }
    }
  }
  return result;
}
} // namespace pta

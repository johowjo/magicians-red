#include "pta/solver.hpp"

#include <hip/hip_runtime.h>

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

double milliseconds(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

void check(hipError_t status, const char *operation) {
  if (status != hipSuccess)
    throw std::runtime_error(std::string(operation) + ": " +
                             hipGetErrorString(status));
}

std::size_t product(std::size_t a, std::size_t b) {
  if (b != 0 && a > std::numeric_limits<std::size_t>::max() / b)
    throw std::overflow_error("HIP dense array dimensions overflow");
  return a * b;
}

dim3 grid_for(std::size_t tasks) {
  const auto blocks = tasks / block_size + (tasks % block_size != 0);
  if (blocks > std::numeric_limits<unsigned int>::max())
    throw std::overflow_error("HIP launch grid is too large");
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

__global__ void discover_edges(const Pair *pairs, std::size_t count,
                               bool is_load, const Node *locations,
                               std::size_t objects, std::size_t vars,
                               std::size_t words, const Word *points,
                               unsigned int *edges, unsigned int *changed) {
  const std::size_t task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count)
    return;
  const Pair pair = pairs[task / objects];
  const Object object = task % objects;
  const Word mask = Word{1} << (object % 64);
  if ((points[pair.first * words + object / 64] & mask) == 0)
    return;
  const Node src = is_load ? locations[object] : pair.second;
  const Node dst = is_load ? pair.second : locations[object];
  if (atomicExch(edges + src * vars + dst, 1U) == 0)
    atomicExch(changed, 1U);
}

__global__ void propagate(std::size_t tasks, std::size_t vars,
                          std::size_t words, const unsigned int *edges,
                          const Word *current, Word *next,
                          unsigned int *changed) {
  const std::size_t task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= tasks)
    return;
  const std::size_t word = task % words;
  const Node dst = task / words % vars;
  const Node src = task / words / vars;
  if (edges[src * vars + dst] == 0)
    return;
  const Word added = current[src * words + word];
  if (added == 0)
    return;
  auto *destination = next + dst * words + word;
  const Word old = atomicOr(destination, added);
  if ((added & ~old) != 0)
    atomicExch(changed, 1U);
}
} // namespace

Result solve_hip_dense(const Workload &w, HipTiming *timing) {
  const auto started = Clock::now();
  if (timing)
    *timing = {};
  Result result{std::vector<std::set<Object>>(w.vars),
                std::vector<std::set<Node>>(w.vars)};
  for (auto pair : w.copy)
    result.edges[pair.first].insert(pair.second);
  if (w.vars == 0 || w.objects == 0) {
    if (timing)
      timing->host_setup_ms = milliseconds(started, Clock::now());
    return result;
  }

  const std::size_t words = w.objects / 64 + (w.objects % 64 != 0);
  const std::size_t point_count = product(w.vars, words);
  const std::size_t edge_count = product(w.vars, w.vars);
  const std::size_t propagation_tasks = product(edge_count, words);
  std::vector<Word> points(point_count, 0);
  std::vector<unsigned int> edges(edge_count, 0);
  for (auto pair : w.addr)
    points[pair.first * words + pair.second / 64] |= Word{1}
                                                     << (pair.second % 64);
  for (auto pair : w.copy)
    edges[pair.first * w.vars + pair.second] = 1;
  const auto host_ready = Clock::now();
  if (timing)
    timing->host_setup_ms = milliseconds(started, host_ready);

  DeviceBuffer<Word> buffer_a(point_count), buffer_b(point_count);
  DeviceBuffer<unsigned int> device_edges(edge_count), changed(1);
  DeviceBuffer<Node> locations(w.objects);
  DeviceBuffer<Pair> loads(w.load.size()), stores(w.store.size());
  const auto allocated = Clock::now();
  if (timing)
    timing->allocation_ms = milliseconds(host_ready, allocated);
  buffer_a.upload(points.data(), point_count);
  device_edges.upload(edges.data(), edge_count);
  locations.upload(w.locations.data(), w.objects);
  loads.upload(w.load.data(), w.load.size());
  stores.upload(w.store.data(), w.store.size());
  const auto uploaded = Clock::now();
  if (timing)
    timing->upload_ms = milliseconds(allocated, uploaded);
  Word *current = buffer_a.ptr;
  Word *next = buffer_b.ptr;

  for (;;) {
    if (timing)
      ++timing->epochs;
    check(hipMemcpy(next, current, product(point_count, sizeof(Word)),
                    hipMemcpyDeviceToDevice),
          "copy points-to epoch");
    check(hipMemset(changed.ptr, 0, sizeof(unsigned int)),
          "clear changed flag");
    if (!w.load.empty()) {
      const auto tasks = product(w.load.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, loads.ptr, tasks, true, locations.ptr, w.objects,
                         w.vars, words, current, device_edges.ptr, changed.ptr);
      if (timing)
        ++timing->kernel_launches;
      check(hipGetLastError(), "launch load discovery");
    }
    if (!w.store.empty()) {
      const auto tasks = product(w.store.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, stores.ptr, tasks, false, locations.ptr, w.objects,
                         w.vars, words, current, device_edges.ptr, changed.ptr);
      if (timing)
        ++timing->kernel_launches;
      check(hipGetLastError(), "launch store discovery");
    }
    hipLaunchKernelGGL(propagate, grid_for(propagation_tasks), dim3(block_size),
                       0, 0, propagation_tasks, w.vars, words, device_edges.ptr,
                       current, next, changed.ptr);
    if (timing)
      ++timing->kernel_launches;
    check(hipGetLastError(), "launch propagation");
    unsigned int host_changed = 0;
    changed.download(&host_changed, 1);
    if (host_changed == 0)
      break;
    std::swap(current, next);
  }
  const auto converged = Clock::now();
  if (timing)
    timing->epochs_wall_ms = milliseconds(uploaded, converged);

  check(hipMemcpy(points.data(), current, product(point_count, sizeof(Word)),
                  hipMemcpyDeviceToHost),
        "download points-to sets");
  device_edges.download(edges.data(), edge_count);
  const auto downloaded = Clock::now();
  if (timing)
    timing->download_ms = milliseconds(converged, downloaded);
  for (Node node = 0; node < w.vars; ++node) {
    for (Node dst = 0; dst < w.vars; ++dst)
      if (edges[node * w.vars + dst] != 0)
        result.edges[node].insert(dst);
    for (std::size_t word = 0; word < words; ++word) {
      Word bits = points[node * words + word];
      while (bits != 0) {
        result.points_to[node].insert(word * 64 + std::countr_zero(bits));
        bits &= bits - 1;
      }
    }
  }
  if (timing)
    timing->materialize_ms = milliseconds(downloaded, Clock::now());
  return result;
}
} // namespace pta

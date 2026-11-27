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

std::size_t add(std::size_t a, std::size_t b) {
  if (b > std::numeric_limits<std::size_t>::max() - a)
    throw std::overflow_error("HIP batch dimensions overflow");
  return a + b;
}

std::size_t product(std::size_t a, std::size_t b) {
  if (b != 0 && a > std::numeric_limits<std::size_t>::max() / b)
    throw std::overflow_error("HIP batch dimensions overflow");
  return a * b;
}

dim3 grid_for(std::size_t tasks) {
  const auto blocks = tasks / block_size + (tasks % block_size != 0);
  if (blocks > std::numeric_limits<unsigned int>::max())
    throw std::overflow_error("HIP batch launch grid is too large");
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

struct Graph {
  std::size_t vars, objects, words;
  std::size_t point_offset, edge_offset, location_offset;
  std::size_t load_offset, store_offset;
  std::size_t propagation_start, load_start, store_start;
};

// The starts are monotone, including for graphs with zero tasks.
__device__ std::size_t graph_for(const Graph *graphs, std::size_t count,
                                 std::size_t task, int kind) {
  std::size_t low = 0, high = count;
  while (low + 1 < high) {
    const auto middle = low + (high - low) / 2;
    const auto start = kind == 0   ? graphs[middle].propagation_start
                       : kind == 1 ? graphs[middle].load_start
                                   : graphs[middle].store_start;
    if (start <= task)
      low = middle;
    else
      high = middle;
  }
  return low;
}

__global__ void discover(const Graph *graphs, std::size_t graph_count,
                         const Pair *pairs, const Node *locations,
                         std::size_t task_count, bool is_load,
                         const Word *points, unsigned int *edges,
                         unsigned int *changed) {
  const std::size_t task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= task_count)
    return;
  const Graph graph =
      graphs[graph_for(graphs, graph_count, task, is_load ? 1 : 2)];
  const auto local = task - (is_load ? graph.load_start : graph.store_start);
  const Object object = local % graph.objects;
  const Pair pair = pairs[(is_load ? graph.load_offset : graph.store_offset) +
                          local / graph.objects];
  const Word mask = Word{1} << (object % 64);
  if ((points[graph.point_offset + pair.first * graph.words + object / 64] &
       mask) == 0)
    return;
  const Node location = locations[graph.location_offset + object];
  const Node source = is_load ? location : pair.second;
  const Node destination = is_load ? pair.second : location;
  if (atomicExch(edges + graph.edge_offset + source * graph.vars + destination,
                 1U) == 0)
    atomicExch(changed, 1U);
}

__global__ void propagate(const Graph *graphs, std::size_t graph_count,
                          std::size_t task_count, const unsigned int *edges,
                          const Word *current, Word *next,
                          unsigned int *changed) {
  const std::size_t task =
      static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= task_count)
    return;
  const Graph graph = graphs[graph_for(graphs, graph_count, task, 0)];
  const auto local = task - graph.propagation_start;
  const auto word = local % graph.words;
  const Node destination = local / graph.words % graph.vars;
  const Node source = local / graph.words / graph.vars;
  if (edges[graph.edge_offset + source * graph.vars + destination] == 0)
    return;
  const Word added = current[graph.point_offset + source * graph.words + word];
  if (added == 0)
    return;
  auto *target = next + graph.point_offset + destination * graph.words + word;
  const Word old = atomicOr(target, added);
  if ((added & ~old) != 0)
    atomicExch(changed, 1U);
}
} // namespace

std::vector<Result> solve_hip_batch_dense(const std::vector<Workload> &batch) {
  std::vector<Result> results;
  results.reserve(batch.size());
  for (const auto &w : batch)
    results.push_back({std::vector<std::set<Object>>(w.vars),
                       std::vector<std::set<Node>>(w.vars)});
  if (batch.empty())
    return results;

  std::vector<Graph> graphs;
  graphs.reserve(batch.size());
  std::vector<Word> points;
  std::vector<unsigned int> edges;
  std::vector<Node> locations;
  std::vector<Pair> loads, stores;
  std::size_t propagation_tasks = 0, load_tasks = 0, store_tasks = 0;
  for (const auto &w : batch) {
    const auto words = w.objects / 64 + (w.objects % 64 != 0);
    const auto edge_count = product(w.vars, w.vars);
    Graph graph{w.vars,        w.objects,     words,
                points.size(), edges.size(),  locations.size(),
                loads.size(),  stores.size(), propagation_tasks,
                load_tasks,    store_tasks};
    points.resize(add(points.size(), product(w.vars, words)), 0);
    edges.resize(add(edges.size(), edge_count), 0);
    locations.insert(locations.end(), w.locations.begin(), w.locations.end());
    loads.insert(loads.end(), w.load.begin(), w.load.end());
    stores.insert(stores.end(), w.store.begin(), w.store.end());
    propagation_tasks = add(propagation_tasks, product(edge_count, words));
    load_tasks = add(load_tasks, product(w.load.size(), w.objects));
    store_tasks = add(store_tasks, product(w.store.size(), w.objects));
    for (const auto pair : w.addr)
      points[graph.point_offset + pair.first * words + pair.second / 64] |=
          Word{1} << (pair.second % 64);
    for (const auto pair : w.copy)
      edges[graph.edge_offset + pair.first * w.vars + pair.second] = 1;
    graphs.push_back(graph);
  }

  if (propagation_tasks != 0) {
    DeviceBuffer<Graph> device_graphs(graphs.size());
    DeviceBuffer<Word> buffer_a(points.size()), buffer_b(points.size());
    DeviceBuffer<unsigned int> device_edges(edges.size()), changed(1);
    DeviceBuffer<Node> device_locations(locations.size());
    DeviceBuffer<Pair> device_loads(loads.size()), device_stores(stores.size());
    device_graphs.upload(graphs.data(), graphs.size());
    buffer_a.upload(points.data(), points.size());
    device_edges.upload(edges.data(), edges.size());
    device_locations.upload(locations.data(), locations.size());
    device_loads.upload(loads.data(), loads.size());
    device_stores.upload(stores.data(), stores.size());
    Word *current = buffer_a.ptr;
    Word *next = buffer_b.ptr;
    for (;;) {
      check(hipMemcpy(next, current, product(points.size(), sizeof(Word)),
                      hipMemcpyDeviceToDevice),
            "copy batch points-to epoch");
      check(hipMemset(changed.ptr, 0, sizeof(unsigned int)),
            "clear batch changed flag");
      if (load_tasks != 0) {
        hipLaunchKernelGGL(discover, grid_for(load_tasks), dim3(block_size), 0,
                           0, device_graphs.ptr, graphs.size(),
                           device_loads.ptr, device_locations.ptr, load_tasks,
                           true, current, device_edges.ptr, changed.ptr);
        check(hipGetLastError(), "launch batch load discovery");
      }
      if (store_tasks != 0) {
        hipLaunchKernelGGL(discover, grid_for(store_tasks), dim3(block_size), 0,
                           0, device_graphs.ptr, graphs.size(),
                           device_stores.ptr, device_locations.ptr, store_tasks,
                           false, current, device_edges.ptr, changed.ptr);
        check(hipGetLastError(), "launch batch store discovery");
      }
      hipLaunchKernelGGL(propagate, grid_for(propagation_tasks),
                         dim3(block_size), 0, 0, device_graphs.ptr,
                         graphs.size(), propagation_tasks, device_edges.ptr,
                         current, next, changed.ptr);
      check(hipGetLastError(), "launch batch propagation");
      unsigned int host_changed = 0;
      changed.download(&host_changed, 1);
      if (host_changed == 0)
        break;
      std::swap(current, next);
    }
    check(hipMemcpy(points.data(), current,
                    product(points.size(), sizeof(Word)),
                    hipMemcpyDeviceToHost),
          "download batch points-to sets");
    device_edges.download(edges.data(), edges.size());
  }

  for (std::size_t index = 0; index < batch.size(); ++index) {
    const auto &graph = graphs[index];
    for (Node source = 0; source < graph.vars; ++source) {
      for (Node destination = 0; destination < graph.vars; ++destination)
        if (edges[graph.edge_offset + source * graph.vars + destination] != 0)
          results[index].edges[source].insert(destination);
      for (std::size_t word = 0; word < graph.words; ++word) {
        Word bits = points[graph.point_offset + source * graph.words + word];
        while (bits != 0) {
          results[index].points_to[source].insert(word * 64 +
                                                  std::countr_zero(bits));
          bits &= bits - 1;
        }
      }
    }
  }
  return results;
}
} // namespace pta

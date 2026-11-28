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
constexpr std::size_t chunk_words = 4;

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
                               bool chunk_indexed, std::size_t chunks,
                               const unsigned int *current_chunks,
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
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    if (chunk_indexed && current_chunks[source * chunks + chunk] == 0)
      continue;
    for (std::size_t lane = 0; lane < chunk_words; ++lane) {
      const auto word = chunk * chunk_words + lane;
      if (word >= words)
        break;
      const Word bits = current[source * words + word];
      if (bits != 0)
        atomicOr(next + destination * words + word, bits);
    }
  }
}

// One block owns each active source; its lanes cover outgoing edges and words.
__global__ void propagate_active(const Node *active, std::size_t words,
                                 const Word *delta,
                                 bool chunk_indexed, std::size_t chunks,
                                 const unsigned int *delta_chunks,
                                 const Node *static_offsets,
                                 const Node *static_outgoing,
                                 const Node *dynamic_offsets,
                                 const Node *dynamic_outgoing,
                                 const unsigned int *dynamic_degree,
                                 Word *next) {
  const Node source = active[blockIdx.x];
  const auto static_degree = static_offsets[source + 1] - static_offsets[source];
  const auto tasks = (static_degree + dynamic_degree[source]) *
                     (chunk_indexed ? chunks : words);
  for (std::size_t task = threadIdx.x; task < tasks; task += blockDim.x) {
    const auto width = chunk_indexed ? chunks : words;
    const auto edge = task / width;
    const auto unit = task % width;
    if (chunk_indexed && delta_chunks[source * chunks + unit] == 0)
      continue;
    const Node destination = edge < static_degree
                                 ? static_outgoing[static_offsets[source] + edge]
                                 : dynamic_outgoing[dynamic_offsets[source] +
                                                    edge - static_degree];
    const auto first_word = chunk_indexed ? unit * chunk_words : unit;
    const auto chunk_end = first_word + chunk_words;
    const auto last_word = chunk_indexed
                               ? (chunk_end < words ? chunk_end : words)
                               : first_word + 1;
    for (auto word = first_word; word < last_word; ++word) {
      const Word bits = delta[source * words + word];
      if (bits != 0)
        atomicOr(next + destination * words + word, bits);
    }
  }
}

__global__ void find_delta(std::size_t tasks, std::size_t words,
                           Word *current, Word *pending,
                           Word *next_delta, unsigned int *active_flags,
                           Node *next_active, unsigned int *next_count,
                           bool chunk_indexed, std::size_t chunks,
                           unsigned int *current_chunks,
                           unsigned int *next_chunks) {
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
  if (chunk_indexed && added != 0) {
    const auto node = task / words;
    const auto chunk = (task % words) / chunk_words;
    atomicExch(current_chunks + node * chunks + chunk, 1U);
    atomicExch(next_chunks + node * chunks + chunk, 1U);
  }
  if (added != 0 &&
      atomicCAS(active_flags + task / words, 0U, 1U) == 0U) {
    // Several changed words may belong to the same destination node.
    const auto slot = atomicAdd(next_count, 1U);
    next_active[slot] = task / words;
  }
}

// A directory entry owns one 256-bit device allocation. Publishing a zeroed
// chunk with CAS lets concurrent destinations insert without an epoch race.
__device__ Word *compact_chunk(Word *const *directory, std::size_t slot) {
  return directory[slot];
}

__device__ Word *ensure_chunk(Word **directory, std::size_t slot,
                              unsigned int *allocation_failed) {
  Word *existing = reinterpret_cast<Word *>(atomicCAS(
      reinterpret_cast<unsigned long long *>(directory + slot), 0ULL, 0ULL));
  if (existing)
    return existing;
  auto *candidate = static_cast<Word *>(malloc(chunk_words * sizeof(Word)));
  if (!candidate) {
    atomicExch(allocation_failed, 1U);
    return nullptr;
  }
  for (std::size_t word = 0; word < chunk_words; ++word)
    candidate[word] = 0;
  __threadfence();
  const auto old = atomicCAS(
      reinterpret_cast<unsigned long long *>(directory + slot), 0ULL,
      reinterpret_cast<unsigned long long>(candidate));
  if (old != 0) {
    free(candidate);
    return reinterpret_cast<Word *>(old);
  }
  return candidate;
}

__device__ void compact_or(Word **directory, std::size_t chunks, Node node,
                           std::size_t word, Word bits,
                           unsigned int *allocation_failed) {
  if (bits == 0)
    return;
  auto *chunk = ensure_chunk(directory,
                             static_cast<std::size_t>(node) * chunks +
                                 word / chunk_words,
                             allocation_failed);
  if (chunk)
    atomicOr(chunk + word % chunk_words, bits);
}

__global__ void compact_seed(const Pair *addresses, std::size_t count,
                             std::size_t chunks, Word **current,
                             Word **delta, unsigned int *allocation_failed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count)
    return;
  const auto pair = addresses[task];
  const auto word = static_cast<std::size_t>(pair.second) / 64;
  const auto bit = Word{1} << (pair.second % 64);
  compact_or(current, chunks, pair.first, word, bit, allocation_failed);
  compact_or(delta, chunks, pair.first, word, bit, allocation_failed);
}

__device__ void compact_add_dynamic_edge(
    Node source, Node destination, std::size_t vars, std::size_t chunks,
    Word *const *current, Word *const *dense_rows, std::size_t words,
    Word **pending, unsigned int *allocation_failed,
    const Node *static_offsets, const Node *static_outgoing,
    const Node *dynamic_offsets, Node *dynamic_outgoing,
    unsigned int *dynamic_degree, const Node *hash_offsets,
    const Node *hash_capacity, Word *hash_slots) {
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
  const auto *dense = dense_rows ? dense_rows[source] : nullptr;
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    const auto *bits = dense ? dense + chunk * chunk_words
                             : compact_chunk(current,
                                 static_cast<std::size_t>(source) * chunks + chunk);
    if (!bits)
      continue;
    for (std::size_t lane = 0; lane < chunk_words &&
                                chunk * chunk_words + lane < words; ++lane)
      compact_or(pending, chunks, destination, chunk * chunk_words + lane,
                 bits[lane], allocation_failed);
  }
}

__global__ void compact_discover_edges(
    const Pair *pairs, std::size_t task_count, bool is_load,
    const Node *locations, std::size_t objects, std::size_t vars,
    std::size_t chunks, Word *const *current, Word *const *delta,
    Word *const *dense_rows, Word *const *dense_delta, std::size_t words,
    Word **pending, unsigned int *allocation_failed,
    const Node *static_offsets, const Node *static_outgoing,
    const Node *dynamic_offsets, Node *dynamic_outgoing,
    unsigned int *dynamic_degree, const Node *hash_offsets,
    const Node *hash_capacity, Word *hash_slots) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= task_count)
    return;
  const Pair pair = pairs[task / objects];
  const Object object = task % objects;
  const auto *delta_row = dense_delta ? dense_delta[pair.first] : nullptr;
  const auto *source_chunk = delta_row
      ? delta_row + (object / 64 / chunk_words) * chunk_words
      : compact_chunk(delta, static_cast<std::size_t>(pair.first) * chunks +
                                 object / (64 * chunk_words));
  if (!source_chunk ||
      (source_chunk[(object / 64) % chunk_words] &
       (Word{1} << (object % 64))) == 0)
    return;
  compact_add_dynamic_edge(is_load ? locations[object] : pair.second,
      is_load ? pair.second : locations[object], vars, chunks, current,
      dense_rows, words, pending, allocation_failed, static_offsets,
      static_outgoing, dynamic_offsets, dynamic_outgoing, dynamic_degree,
      hash_offsets, hash_capacity, hash_slots);
}

// Blocks split active pointer constraints into object tiles. This retains
// enough parallelism when one pointer has a large delta or many constraints.
__global__ void compact_discover_active(
    const Node *active, const Pair *pairs, const Node *pair_offsets,
    bool is_load, const Node *locations, std::size_t objects,
    std::size_t vars, std::size_t chunks, std::size_t words,
    Word *const *current, Word *const *delta,
    Word *const *dense_rows, Word *const *dense_delta,
    Word **pending, unsigned int *allocation_failed,
    const Node *static_offsets, const Node *static_outgoing,
    const Node *dynamic_offsets, Node *dynamic_outgoing,
    unsigned int *dynamic_degree, const Node *hash_offsets,
    const Node *hash_capacity, Word *hash_slots) {
  const Node pointer = active[blockIdx.x];
  const auto pair_index = pair_offsets[pointer] + blockIdx.y;
  const auto object = static_cast<std::size_t>(blockIdx.z) * block_size +
                      threadIdx.x;
  if (pair_index >= pair_offsets[pointer + 1] || object >= objects)
    return;
  const auto *row = dense_delta ? dense_delta[pointer] : nullptr;
  const auto *bits = row ? row + object / 64
      : compact_chunk(delta, static_cast<std::size_t>(pointer) * chunks +
                                 object / (64 * chunk_words));
  const Word value = row ? *bits : bits ? bits[(object / 64) % chunk_words] : 0;
  if ((value & (Word{1} << (object % 64))) == 0)
    return;
  const Node other = pairs[pair_index].second;
  compact_add_dynamic_edge(is_load ? locations[object] : other,
      is_load ? other : locations[object], vars, chunks, current,
      dense_rows, words, pending, allocation_failed, static_offsets,
      static_outgoing, dynamic_offsets, dynamic_outgoing, dynamic_degree,
      hash_offsets, hash_capacity, hash_slots);
}

__global__ void compact_propagate(
    const Node *active, std::size_t chunks, std::size_t words,
    Word *const *delta, Word *const *dense_delta,
    const Node *static_offsets, const Node *static_outgoing,
    const Node *dynamic_offsets, const Node *dynamic_outgoing,
    const unsigned int *dynamic_degree, Word **pending,
    unsigned int *allocation_failed) {
  const Node source = active[blockIdx.x];
  const auto *delta_row = dense_delta ? dense_delta[source] : nullptr;
  const auto static_degree = static_offsets[source + 1] - static_offsets[source];
  const auto tasks = (static_degree + dynamic_degree[source]) * chunks;
  for (std::size_t task = threadIdx.x; task < tasks; task += blockDim.x) {
    const auto edge = task / chunks;
    const auto chunk = task % chunks;
    const auto *bits = delta_row ? delta_row + chunk * chunk_words
        : compact_chunk(delta, static_cast<std::size_t>(source) * chunks + chunk);
    if (!bits)
      continue;
    const Node destination = edge < static_degree
                                 ? static_outgoing[static_offsets[source] + edge]
                                 : dynamic_outgoing[dynamic_offsets[source] +
                                                    edge - static_degree];
    for (std::size_t lane = 0;
         lane < chunk_words && chunk * chunk_words + lane < words; ++lane)
      compact_or(pending, chunks, destination, chunk * chunk_words + lane,
                 bits[lane], allocation_failed);
  }
}

__global__ void classify_compact_sources(
    const Node *active, std::size_t active_count, std::size_t vars,
    std::size_t chunks, std::size_t words, Word *const *delta,
    Word *const *dense_delta, const Node *static_offsets,
    const unsigned int *dynamic_degree, unsigned int tiny_limit,
    unsigned int medium_limit, Node *buckets, unsigned int *counts) {
  const auto index = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (index >= active_count)
    return;
  const Node source = active[index];
  const auto *dense = dense_delta ? dense_delta[source] : nullptr;
  std::size_t occupied = 0;
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    if (dense) {
      bool nonzero = false;
      for (std::size_t lane = 0;
           lane < chunk_words && chunk * chunk_words + lane < words; ++lane)
        nonzero |= dense[chunk * chunk_words + lane] != 0;
      occupied += nonzero;
    } else {
      occupied += delta[static_cast<std::size_t>(source) * chunks + chunk] != nullptr;
    }
  }
  const auto degree = static_offsets[source + 1] - static_offsets[source] +
                      dynamic_degree[source];
  // Compare by division so a very large graph cannot overflow the product.
  const unsigned int bucket = occupied == 0 || degree <= tiny_limit / occupied
                                  ? 0
                              : degree <= medium_limit / occupied ? 1 : 2;
  const auto slot = atomicAdd(counts + bucket, 1U);
  buckets[static_cast<std::size_t>(bucket) * vars + slot] = source;
}

__global__ void compact_find_delta(
    std::size_t slots, std::size_t chunks, Word **current, Word **pending,
    Word *const *dense_rows, std::size_t words,
    Word **next_delta, unsigned int *active_flags, Node *next_active,
    unsigned int *next_count, const Node *load_offsets,
    const Node *store_offsets, Node *next_indirect_active,
    unsigned int *next_indirect_count,
    unsigned int *allocation_failed) {
  const auto slot = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (slot >= slots)
    return;
  auto *incoming = pending[slot];
  if (!incoming)
    return;
  const auto node = slot / chunks;
  const auto chunk = slot % chunks;
  auto *dense = dense_rows ? dense_rows[node] : nullptr;
  auto *known = dense ? nullptr : current[slot];
  Word added[chunk_words];
  bool changed = false;
  for (std::size_t lane = 0; lane < chunk_words; ++lane) {
    const auto word = chunk * chunk_words + lane;
    const Word old = dense && word < words ? dense[word]
                     : known ? known[lane] : 0ULL;
    added[lane] = incoming[lane] & ~old;
    changed |= added[lane] != 0;
  }
  if (changed) {
    if (!dense && !known)
      known = ensure_chunk(current, slot, allocation_failed);
    auto *next = ensure_chunk(next_delta, slot, allocation_failed);
    if ((dense || known) && next) {
      for (std::size_t lane = 0; lane < chunk_words; ++lane) {
        const auto word = chunk * chunk_words + lane;
        if (dense && word < words)
          dense[word] |= added[lane];
        else if (known)
          known[lane] |= added[lane];
        next[lane] = added[lane];
      }
      if (atomicCAS(active_flags + node, 0U, 1U) == 0U) {
        const auto index = atomicAdd(next_count, 1U);
        next_active[index] = node;
        if (next_indirect_active &&
            (load_offsets[node] != load_offsets[node + 1] ||
             store_offsets[node] != store_offsets[node + 1])) {
          const auto indirect_index = atomicAdd(next_indirect_count, 1U);
          next_indirect_active[indirect_index] = node;
        }
      }
    }
  }
  pending[slot] = nullptr;
  free(incoming);
}

__global__ void compact_free(std::size_t slots, Word **directory) {
  const auto slot = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (slot < slots && directory[slot]) {
    free(directory[slot]);
    directory[slot] = nullptr;
  }
}

__global__ void compact_materialize(std::size_t slots, std::size_t chunks,
                                    std::size_t words, Word *const *directory,
                                    Word *const *dense_rows,
                                    Word *dense) {
  const auto slot = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (slot >= slots)
    return;
  const auto node = slot / chunks;
  const auto *row = dense_rows ? dense_rows[node] : nullptr;
  const auto *bits = row ? row + (slot % chunks) * chunk_words
                         : directory[slot];
  if (!bits)
    return;
  const auto chunk = slot % chunks;
  for (std::size_t lane = 0; lane < chunk_words; ++lane) {
    const auto word = chunk * chunk_words + lane;
    if (word < words)
      dense[node * words + word] = bits[lane];
  }
}

__global__ void compact_count_chunks(std::size_t slots, Word *const *current,
                                     Word *const *pending,
                                     Word *const *delta_a,
                                     Word *const *delta_b,
                                     Word *const *dense_rows,
                                     Word *const *dense_delta_a,
                                     Word *const *dense_delta_b,
                                     std::size_t chunks,
                                     unsigned int *count) {
  const auto slot = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (slot >= slots)
    return;
  const unsigned int live = (current[slot] != nullptr) +
                            (pending[slot] != nullptr) +
                            (delta_a[slot] != nullptr) +
                            (delta_b[slot] != nullptr);
  if (live)
    atomicAdd(count, live);
  if (slot % chunks == 0) {
    const auto node = slot / chunks;
    const unsigned int rows =
        (dense_rows && dense_rows[node] != nullptr) +
        (dense_delta_a && dense_delta_a[node] != nullptr) +
        (dense_delta_b && dense_delta_b[node] != nullptr);
    if (rows)
      atomicAdd(count + 1, rows);
  }
}

__global__ void convert_current_sets(
    const Node *candidates, std::size_t candidate_limit,
    const unsigned int *device_candidate_count,
    std::size_t words, std::size_t chunks,
    Word **current, Word **dense_rows, int policy,
    unsigned int *allocation_failed, unsigned int *conversion_count,
    unsigned long long *conversion_bytes) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  const auto count = device_candidate_count ? *device_candidate_count
                                           : candidate_limit;
  if (task >= count)
    return;
  const auto node = static_cast<std::size_t>(candidates[task]);
  auto *dense = dense_rows[node];
  std::size_t occupied = 0, cardinality = 0;
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    const auto *bits = dense ? dense + chunk * chunk_words
                             : current[node * chunks + chunk];
    if (!bits)
      continue;
    bool nonempty = false;
    for (std::size_t lane = 0; lane < chunk_words &&
                                chunk * chunk_words + lane < words; ++lane) {
      const auto value = bits[lane];
      nonempty |= value != 0;
      cardinality += __popcll(value);
    }
    occupied += nonempty;
  }
  const auto dense_bytes = words * sizeof(Word);
  const auto compact_bytes = occupied * chunk_words * sizeof(Word);
  const bool promote = words >= 8 &&
      (policy == 1 ? cardinality >= 256
                   : cardinality >= 64 && compact_bytes * 4 >= dense_bytes * 3);
  const bool demote = policy == 1 ? cardinality <= 128
                                  : cardinality < 32 || compact_bytes * 2 <= dense_bytes;
  if (!dense && promote) {
    auto *row = static_cast<Word *>(malloc(dense_bytes));
    if (!row) {
      atomicExch(allocation_failed, 1U);
      return;
    }
    for (std::size_t word = 0; word < words; ++word) {
      auto *bits = current[node * chunks + word / chunk_words];
      row[word] = bits ? bits[word % chunk_words] : 0ULL;
    }
    __threadfence();
    dense_rows[node] = row;
    for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
      auto *bits = current[node * chunks + chunk];
      if (bits) {
        current[node * chunks + chunk] = nullptr;
        free(bits);
      }
    }
    atomicAdd(conversion_count, 1U);
    atomicAdd(conversion_bytes,
              static_cast<unsigned long long>(dense_bytes + compact_bytes));
  } else if (dense && demote) {
    for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
      bool nonempty = false;
      for (std::size_t lane = 0; lane < chunk_words &&
                                  chunk * chunk_words + lane < words; ++lane)
        nonempty |= dense[chunk * chunk_words + lane] != 0;
      if (!nonempty)
        continue;
      auto *bits = ensure_chunk(current, node * chunks + chunk,
                                allocation_failed);
      if (!bits)
        return;
      for (std::size_t lane = 0; lane < chunk_words; ++lane) {
        const auto word = chunk * chunk_words + lane;
        bits[lane] = word < words ? dense[word] : 0ULL;
      }
    }
    dense_rows[node] = nullptr;
    free(dense);
    atomicAdd(conversion_count, 1U);
    atomicAdd(conversion_bytes,
              static_cast<unsigned long long>(dense_bytes + compact_bytes));
  }
}

// Delta rows live for one epoch. Convert only the nodes queued for that epoch;
// the next delta is always assembled in chunks by compact_find_delta.
__global__ void convert_delta_sets(
    const Node *candidates, std::size_t candidate_limit,
    const unsigned int *device_candidate_count,
    std::size_t words, std::size_t chunks, Word **delta,
    Word **dense_delta, const Node *static_offsets,
    const unsigned int *dynamic_degree,
    const unsigned int *indirect_sources, int policy,
    unsigned int *allocation_failed,
    unsigned int *conversion_count,
    unsigned long long *conversion_bytes) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  const auto count = device_candidate_count ? *device_candidate_count
                                           : candidate_limit;
  if (task >= count)
    return;
  const auto node = static_cast<std::size_t>(candidates[task]);
  // Conversion pays for a full-row copy. Low-fanout deltas rarely read the
  // row enough times to recover that cost; indirect sources are read by the
  // discovery pass even without outgoing copy edges.
  const auto readers = static_offsets[node + 1] - static_offsets[node] +
                       dynamic_degree[node];
  if (readers < 8 && !indirect_sources[node])
    return;
  std::size_t occupied = 0, cardinality = 0;
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    const auto *bits = delta[node * chunks + chunk];
    if (!bits)
      continue;
    bool nonempty = false;
    for (std::size_t lane = 0; lane < chunk_words &&
                                chunk * chunk_words + lane < words; ++lane) {
      nonempty |= bits[lane] != 0;
      cardinality += __popcll(bits[lane]);
    }
    occupied += nonempty;
  }
  const auto dense_bytes = words * sizeof(Word);
  const auto compact_bytes = occupied * chunk_words * sizeof(Word);
  const bool promote = words >= 8 &&
      (policy == 1 ? cardinality >= 256
                   : cardinality >= 64 && compact_bytes * 4 >= dense_bytes * 3);
  if (!promote)
    return;
  auto *row = static_cast<Word *>(malloc(dense_bytes));
  if (!row) {
    atomicExch(allocation_failed, 1U);
    return;
  }
  for (std::size_t word = 0; word < words; ++word) {
    const auto *bits = delta[node * chunks + word / chunk_words];
    row[word] = bits ? bits[word % chunk_words] : 0ULL;
  }
  __threadfence();
  dense_delta[node] = row;
  for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
    auto *bits = delta[node * chunks + chunk];
    if (bits) {
      delta[node * chunks + chunk] = nullptr;
      free(bits);
    }
  }
  atomicAdd(conversion_count, 1U);
  atomicAdd(conversion_bytes,
            static_cast<unsigned long long>(dense_bytes + compact_bytes));
}

__global__ void free_dense_rows(std::size_t vars, Word **dense_rows) {
  const auto node = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (node < vars && dense_rows[node]) {
    free(dense_rows[node]);
    dense_rows[node] = nullptr;
  }
}
} // namespace

static Result solve_hip_worklist_impl(const Workload &w,
                                     HipWorklistTiming *timing,
                                     bool chunk_indexed, bool compact,
                                     int adaptive_policy,
                                     bool active_discovery,
                                     unsigned int tiny_limit = 0,
                                     unsigned int medium_limit = 0);

Result solve_hip_worklist(const Workload &w) {
  return solve_hip_worklist(w, nullptr);
}

Result solve_hip_worklist(const Workload &w, HipWorklistTiming *timing) {
  return solve_hip_worklist_impl(w, timing, false, false, 0, false);
}

Result solve_hip_worklist_chunk_indexed(const Workload &w,
                                       HipWorklistTiming *timing) {
  return solve_hip_worklist_impl(w, timing, true, false, 0, false);
}

Result solve_hip_worklist_compact(const Workload &w,
                                 HipWorklistTiming *timing) {
  return solve_hip_worklist_impl(w, timing, false, true, 0, false);
}

Result solve_hip_worklist_compact_active(const Workload &w,
                                          HipWorklistTiming *timing) {
  return solve_hip_worklist_impl(w, timing, false, true, 0, true);
}

Result solve_hip_worklist_compact_bucketed(const Workload &w,
                                           unsigned int tiny_limit,
                                           unsigned int medium_limit,
                                           HipWorklistTiming *timing) {
  if (tiny_limit == 0)
    throw std::invalid_argument("invalid HIP scheduling bucket limits");
  return solve_hip_worklist_impl(w, timing, false, true, 0, true,
                                 tiny_limit, medium_limit);
}

Result solve_hip_worklist_adaptive(const Workload &w,
                                  HipRepresentationPolicy policy,
                                  HipWorklistTiming *timing) {
  const auto selected = policy == HipRepresentationPolicy::cardinality ? 1 : 2;
  return solve_hip_worklist_impl(w, timing, false, true, selected, false);
}

Result solve_hip_worklist_adaptive_active(const Workload &w,
                                         HipRepresentationPolicy policy,
                                         HipWorklistTiming *timing) {
  const auto selected = policy == HipRepresentationPolicy::cardinality ? 1 : 2;
  return solve_hip_worklist_impl(w, timing, false, true, selected, true);
}

Result solve_hip_worklist_adaptive_bucketed(const Workload &w,
                                            HipRepresentationPolicy policy,
                                            unsigned int tiny_limit,
                                            unsigned int medium_limit,
                                            HipWorklistTiming *timing) {
  if (tiny_limit == 0)
    throw std::invalid_argument("invalid HIP scheduling bucket limits");
  const int selected = policy == HipRepresentationPolicy::cardinality ? 1 : 2;
  return solve_hip_worklist_impl(w, timing, false, true, selected, true,
                                 tiny_limit, medium_limit);
}

Result solve_hip_worklist_impl(const Workload &w, HipWorklistTiming *timing,
                              bool chunk_indexed, bool compact,
                              int adaptive_policy,
                              bool active_discovery,
                              unsigned int tiny_limit,
                              unsigned int medium_limit) {
  const bool bucketed = tiny_limit != 0 || medium_limit != 0;
  if (bucketed && (tiny_limit == 0 || medium_limit < tiny_limit))
    throw std::invalid_argument("invalid HIP scheduling bucket limits");
  if (timing)
    *timing = {};
  std::size_t baseline_free = 0, total_device_memory = 0;
  if (timing)
    check(hipMemGetInfo(&baseline_free, &total_device_memory),
          "measure initial HIP free memory");
  auto sample_peak = [&] {
    if (!timing)
      return;
    std::size_t free_memory = 0, total_memory = 0;
    check(hipMemGetInfo(&free_memory, &total_memory),
          "measure HIP device memory");
    if (baseline_free > free_memory)
      timing->peak_device_bytes =
          std::max(timing->peak_device_bytes, baseline_free - free_memory);
  };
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
  const auto chunks = words / chunk_words + (words % chunk_words != 0);
  const auto point_count = product(w.vars, words);
  const auto chunk_slots = product(w.vars, chunks);
  std::vector<Word> points(point_count, 0);
  std::vector<unsigned int> seeded_chunks(
      chunk_indexed ? product(w.vars, chunks) : 0, 0);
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

  auto make_indirect_index = [&](const std::vector<Pair> &constraints) {
    std::vector<Pair> sorted = constraints;
    std::sort(sorted.begin(), sorted.end(), [](const Pair &a, const Pair &b) {
      return a.first < b.first ||
             (a.first == b.first && a.second < b.second);
    });
    std::vector<Node> offsets(w.vars + 1, 0);
    for (const auto pair : sorted)
      ++offsets[pair.first + 1];
    for (Node source = 0; source < w.vars; ++source)
      offsets[source + 1] += offsets[source];
    return std::pair{std::move(sorted), std::move(offsets)};
  };
  auto [active_loads, load_offsets] = active_discovery
      ? make_indirect_index(w.load)
      : std::pair{std::vector<Pair>{}, std::vector<Node>{}};
  auto [active_stores, store_offsets] = active_discovery
      ? make_indirect_index(w.store)
      : std::pair{std::vector<Pair>{}, std::vector<Node>{}};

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
    if (chunk_indexed)
      seeded_chunks[pair.first * chunks + pair.second / (64 * chunk_words)] = 1;
    seeded[pair.first] = 1;
  }
  for (Node source = 0; source < w.vars; ++source)
    if (seeded[source])
      active.push_back(source);
  std::vector<Node> indirect_active;
  if (active_discovery)
    for (const auto source : active)
      if (load_offsets[source] != load_offsets[source + 1] ||
          store_offsets[source] != store_offsets[source + 1])
        indirect_active.push_back(source);
  std::size_t max_load_degree = 0, max_store_degree = 0;
  if (active_discovery) {
    for (Node source = 0; source < w.vars; ++source) {
      max_load_degree = std::max<std::size_t>(
          max_load_degree, load_offsets[source + 1] - load_offsets[source]);
      max_store_degree = std::max<std::size_t>(
          max_store_degree, store_offsets[source + 1] - store_offsets[source]);
    }
    if (max_load_degree > 65535 || max_store_degree > 65535 ||
        (w.objects + block_size - 1) / block_size > 65535)
      throw std::overflow_error("active discovery grid dimension is too large");
  }
  if (active.empty()) {
    for (const auto pair : static_edges)
      result.edges[pair.first].insert(pair.second);
    return result;
  }
  if (w.vars > std::numeric_limits<unsigned int>::max())
    throw std::overflow_error("HIP active-source count is too large");
  if (timing)
    phase(timing->setup_ms);

  DeviceBuffer<Word> buffer_a(compact ? 0 : point_count),
      buffer_b(compact ? 0 : point_count);
  DeviceBuffer<Word> delta_a(compact ? 0 : point_count),
      delta_b(compact ? 0 : point_count);
  DeviceBuffer<Word *> compact_current(compact ? chunk_slots : 0),
      compact_pending(compact ? chunk_slots : 0),
      compact_delta_a(compact ? chunk_slots : 0),
      compact_delta_b(compact ? chunk_slots : 0);
  DeviceBuffer<Word *> dense_rows(adaptive_policy ? w.vars : 0);
  DeviceBuffer<Word *> dense_delta_a(adaptive_policy ? w.vars : 0),
      dense_delta_b(adaptive_policy ? w.vars : 0);
  DeviceBuffer<unsigned int> device_indirect_sources(adaptive_policy ? w.vars : 0);
  DeviceBuffer<unsigned int> compact_allocation_failed(compact ? 1 : 0);
  DeviceBuffer<unsigned int> compact_live_count(compact && timing ? 2 : 0),
      device_conversion_count(adaptive_policy ? 1 : 0);
  DeviceBuffer<unsigned long long> device_conversion_bytes(adaptive_policy ? 1 : 0);
  DeviceBuffer<Pair> device_addresses(compact ? w.addr.size() : 0);
  DeviceBuffer<unsigned int> current_chunk_flags(seeded_chunks.size()),
      delta_chunk_a(seeded_chunks.size()),
      delta_chunk_b(seeded_chunks.size());
  DeviceBuffer<unsigned int> dynamic_degree(w.vars), active_flags(w.vars),
      device_next_count(active_discovery ? 2 : 1);
  DeviceBuffer<Node> device_static_offsets(static_offsets.size()),
      device_static_outgoing(static_outgoing.size()),
      device_dynamic_offsets(dynamic_offsets.size()),
      device_dynamic_outgoing(dynamic_offsets.back()),
      device_hash_offsets(hash_offsets.size()),
      device_hash_capacities(hash_capacities.size()),
      device_active_a(w.vars), device_active_b(w.vars),
      device_locations(w.objects);
  DeviceBuffer<Node> device_indirect_a(active_discovery ? w.vars : 0),
      device_indirect_b(active_discovery ? w.vars : 0);
  DeviceBuffer<Node> device_buckets(bucketed ? product(w.vars, 3) : 0);
  DeviceBuffer<unsigned int> device_bucket_counts(bucketed ? 3 : 0);
  DeviceBuffer<Word> device_hash_slots(hash_slots.size());
  DeviceBuffer<Pair> device_loads(w.load.size()), device_stores(w.store.size());
  DeviceBuffer<Node> device_load_offsets(load_offsets.size()),
      device_store_offsets(store_offsets.size());
  if (timing && !compact)
    timing->peak_pt_storage_bytes =
        product(point_count, sizeof(Word)) * 4 +
        (chunk_indexed ? product(seeded_chunks.size(),
                                 3 * sizeof(unsigned int)) : 0);
  auto sample_compact_storage = [&](std::size_t output_bytes = 0) {
    if (!compact || !timing)
      return;
    check(hipMemset(compact_live_count.ptr, 0, 2 * sizeof(unsigned int)),
          "clear compact live chunk count");
    hipLaunchKernelGGL(compact_count_chunks, grid_for(chunk_slots),
                       dim3(block_size), 0, 0, chunk_slots,
                       compact_current.ptr, compact_pending.ptr,
                       compact_delta_a.ptr, compact_delta_b.ptr,
                       dense_rows.ptr, dense_delta_a.ptr, dense_delta_b.ptr,
                       chunks,
                       compact_live_count.ptr);
    check(hipGetLastError(), "launch compact live chunk count");
    unsigned int counts[2] = {0, 0};
    compact_live_count.download(counts, 2);
    const auto bytes = product(chunk_slots, 4 * sizeof(Word *)) +
                       product(counts[0], chunk_words * sizeof(Word)) +
                       (adaptive_policy ? product(w.vars, 3 * sizeof(Word *)) +
                           product(counts[1], product(words, sizeof(Word))) : 0) +
                       output_bytes;
    timing->peak_pt_storage_bytes =
        std::max(timing->peak_pt_storage_bytes, bytes);
  };
  sample_peak();
  if (timing)
    phase(timing->allocation_ms);
  if (compact) {
    check(hipMemset(compact_current.ptr, 0,
                    product(chunk_slots, sizeof(Word *))),
          "clear compact current directory");
    check(hipMemset(compact_pending.ptr, 0,
                    product(chunk_slots, sizeof(Word *))),
          "clear compact pending directory");
    check(hipMemset(compact_delta_a.ptr, 0,
                    product(chunk_slots, sizeof(Word *))),
          "clear compact delta directory");
    check(hipMemset(compact_delta_b.ptr, 0,
                    product(chunk_slots, sizeof(Word *))),
          "clear compact next delta directory");
    check(hipMemset(compact_allocation_failed.ptr, 0, sizeof(unsigned int)),
          "clear compact allocation failure");
    if (adaptive_policy) {
      std::vector<unsigned int> indirect_sources(w.vars, 0);
      for (const auto pair : w.load)
        indirect_sources[pair.first] = 1;
      for (const auto pair : w.store)
        indirect_sources[pair.first] = 1;
      device_indirect_sources.upload(indirect_sources.data(), w.vars);
      check(hipMemset(dense_rows.ptr, 0, product(w.vars, sizeof(Word *))),
            "clear adaptive dense row directory");
      check(hipMemset(dense_delta_a.ptr, 0, product(w.vars, sizeof(Word *))),
            "clear first dense delta directory");
      check(hipMemset(dense_delta_b.ptr, 0, product(w.vars, sizeof(Word *))),
            "clear second dense delta directory");
      check(hipMemset(device_conversion_count.ptr, 0, sizeof(unsigned int)),
            "clear conversion count");
      check(hipMemset(device_conversion_bytes.ptr, 0,
                      sizeof(unsigned long long)),
            "clear conversion bytes");
    }
    device_addresses.upload(w.addr.data(), w.addr.size());
    hipLaunchKernelGGL(compact_seed, grid_for(w.addr.size()), dim3(block_size),
                       0, 0, device_addresses.ptr, w.addr.size(), chunks,
                       compact_current.ptr, compact_delta_a.ptr,
                       compact_allocation_failed.ptr);
    check(hipGetLastError(), "launch compact seed");
  } else {
    buffer_a.upload(points.data(), point_count);
    delta_a.upload(points.data(), point_count);
    check(hipMemset(buffer_b.ptr, 0, product(point_count, sizeof(Word))),
          "clear pending points-to updates");
  }
  if (chunk_indexed) {
    current_chunk_flags.upload(seeded_chunks.data(), seeded_chunks.size());
    delta_chunk_a.upload(seeded_chunks.data(), seeded_chunks.size());
  }
  check(hipMemset(dynamic_degree.ptr, 0, product(w.vars, sizeof(unsigned int))),
        "clear dynamic edge degrees");
  device_static_offsets.upload(static_offsets.data(), static_offsets.size());
  device_static_outgoing.upload(static_outgoing.data(), static_outgoing.size());
  device_dynamic_offsets.upload(dynamic_offsets.data(), dynamic_offsets.size());
  device_hash_offsets.upload(hash_offsets.data(), hash_offsets.size());
  device_hash_capacities.upload(hash_capacities.data(), hash_capacities.size());
  device_hash_slots.upload(hash_slots.data(), hash_slots.size());
  device_locations.upload(w.locations.data(), w.objects);
  device_loads.upload(active_discovery ? active_loads.data() : w.load.data(),
                      w.load.size());
  device_stores.upload(active_discovery ? active_stores.data() : w.store.data(),
                       w.store.size());
  device_load_offsets.upload(load_offsets.data(), load_offsets.size());
  device_store_offsets.upload(store_offsets.data(), store_offsets.size());
  device_active_a.upload(active.data(), active.size());
  device_indirect_a.upload(indirect_active.data(), indirect_active.size());
  if (timing)
    phase(timing->upload_ms);
  auto run_conversion = [&](const Node *candidates, std::size_t candidate_limit,
                            const unsigned int *device_candidate_count,
                            Word **delta_directory, Word **dense_delta_directory) {
    if (!adaptive_policy)
      return;
    const auto start = Clock::now();
    hipLaunchKernelGGL(convert_current_sets, grid_for(candidate_limit),
                       dim3(block_size), 0, 0, candidates, candidate_limit,
                       device_candidate_count, words, chunks,
                       compact_current.ptr, dense_rows.ptr, adaptive_policy,
                       compact_allocation_failed.ptr,
                       device_conversion_count.ptr,
                       device_conversion_bytes.ptr);
    check(hipGetLastError(), "launch adaptive set conversion");
    hipLaunchKernelGGL(convert_delta_sets, grid_for(candidate_limit),
                       dim3(block_size), 0, 0, candidates, candidate_limit,
                       device_candidate_count, words, chunks,
                       delta_directory, dense_delta_directory,
                       device_static_offsets.ptr, dynamic_degree.ptr,
                       device_indirect_sources.ptr, adaptive_policy,
                       compact_allocation_failed.ptr,
                       device_conversion_count.ptr,
                       device_conversion_bytes.ptr);
    check(hipGetLastError(), "launch adaptive delta conversion");
    if (timing) {
      check(hipDeviceSynchronize(), "synchronize adaptive set conversion");
      timing->conversion_ms += elapsed_ms(start);
      phase_start = Clock::now();
    }
  };
  run_conversion(device_active_a.ptr, active.size(), nullptr,
                 compact_delta_a.ptr, dense_delta_a.ptr);
  sample_compact_storage();
  sample_peak();
  Word *current = buffer_a.ptr, *pending = buffer_b.ptr;
  Word *delta = delta_a.ptr, *next_delta = delta_b.ptr;
  Word **compact_delta = compact_delta_a.ptr;
  Word **compact_next_delta = compact_delta_b.ptr;
  Word **dense_delta = dense_delta_a.ptr;
  Word **dense_next_delta = dense_delta_b.ptr;
  unsigned int *delta_chunks = delta_chunk_a.ptr;
  unsigned int *next_chunks = delta_chunk_b.ptr;
  Node *active_nodes = device_active_a.ptr, *next_active = device_active_b.ptr;
  Node *indirect_nodes = device_indirect_a.ptr,
       *next_indirect = device_indirect_b.ptr;
  std::size_t active_count = active.size();
  std::size_t indirect_count = indirect_active.size();
  unsigned int next_count = 0;

  while (active_count != 0) {
    if (timing)
      ++timing->epochs;
    check(hipMemset(active_flags.ptr, 0, product(w.vars, sizeof(unsigned int))),
          "clear worklist active flags");
    check(hipMemset(device_next_count.ptr, 0,
                    (active_discovery ? 2 : 1) * sizeof(unsigned int)),
          "clear next active count");
    if (chunk_indexed)
      check(hipMemset(next_chunks, 0,
                      product(seeded_chunks.size(), sizeof(unsigned int))),
            "clear next occupied chunks");
    if (timing)
      phase(timing->prepare_ms, true);
    if (!w.load.empty() && active_discovery) {
      if (indirect_count != 0) {
        hipLaunchKernelGGL(compact_discover_active,
                           dim3(indirect_count, max_load_degree,
                                (w.objects + block_size - 1) / block_size),
                           dim3(block_size), 0, 0, indirect_nodes,
                           device_loads.ptr, device_load_offsets.ptr, true,
                           device_locations.ptr, w.objects, w.vars, chunks,
                           words, compact_current.ptr, compact_delta,
                           dense_rows.ptr, dense_delta, compact_pending.ptr,
                           compact_allocation_failed.ptr,
                           device_static_offsets.ptr,
                           device_static_outgoing.ptr,
                           device_dynamic_offsets.ptr,
                           device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                           device_hash_offsets.ptr, device_hash_capacities.ptr,
                           device_hash_slots.ptr);
        check(hipGetLastError(), "launch active load discovery");
      }
    } else if (!w.load.empty() && compact) {
      const auto tasks = product(w.load.size(), w.objects);
      hipLaunchKernelGGL(compact_discover_edges, grid_for(tasks),
                         dim3(block_size), 0, 0, device_loads.ptr, tasks,
                         true, device_locations.ptr, w.objects, w.vars, chunks,
                         compact_current.ptr, compact_delta, dense_rows.ptr,
                         dense_delta,
                         words,
                         compact_pending.ptr, compact_allocation_failed.ptr,
                         device_static_offsets.ptr, device_static_outgoing.ptr,
                         device_dynamic_offsets.ptr, device_dynamic_outgoing.ptr,
                         dynamic_degree.ptr, device_hash_offsets.ptr,
                         device_hash_capacities.ptr, device_hash_slots.ptr);
      check(hipGetLastError(), "launch compact load discovery");
    } else if (!w.load.empty()) {
      const auto tasks = product(w.load.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_loads.ptr, tasks, true, device_locations.ptr,
                         w.objects, w.vars, words, current, delta, pending,
                         chunk_indexed, chunks, current_chunk_flags.ptr,
                         device_static_offsets.ptr, device_static_outgoing.ptr,
                         device_dynamic_offsets.ptr, device_dynamic_outgoing.ptr,
                         dynamic_degree.ptr, device_hash_offsets.ptr,
                         device_hash_capacities.ptr, device_hash_slots.ptr);
      check(hipGetLastError(), "launch worklist load discovery");
    }
    if (!w.store.empty() && active_discovery) {
      if (indirect_count != 0) {
        hipLaunchKernelGGL(compact_discover_active,
                           dim3(indirect_count, max_store_degree,
                                (w.objects + block_size - 1) / block_size),
                           dim3(block_size), 0, 0, indirect_nodes,
                           device_stores.ptr, device_store_offsets.ptr, false,
                           device_locations.ptr, w.objects, w.vars, chunks,
                           words, compact_current.ptr, compact_delta,
                           dense_rows.ptr, dense_delta, compact_pending.ptr,
                           compact_allocation_failed.ptr,
                           device_static_offsets.ptr,
                           device_static_outgoing.ptr,
                           device_dynamic_offsets.ptr,
                           device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                           device_hash_offsets.ptr, device_hash_capacities.ptr,
                           device_hash_slots.ptr);
        check(hipGetLastError(), "launch active store discovery");
      }
    } else if (!w.store.empty() && compact) {
      const auto tasks = product(w.store.size(), w.objects);
      hipLaunchKernelGGL(compact_discover_edges, grid_for(tasks),
                         dim3(block_size), 0, 0, device_stores.ptr, tasks,
                         false, device_locations.ptr, w.objects, w.vars, chunks,
                         compact_current.ptr, compact_delta, dense_rows.ptr,
                         dense_delta,
                         words,
                         compact_pending.ptr, compact_allocation_failed.ptr,
                         device_static_offsets.ptr, device_static_outgoing.ptr,
                         device_dynamic_offsets.ptr, device_dynamic_outgoing.ptr,
                         dynamic_degree.ptr, device_hash_offsets.ptr,
                         device_hash_capacities.ptr, device_hash_slots.ptr);
      check(hipGetLastError(), "launch compact store discovery");
    } else if (!w.store.empty()) {
      const auto tasks = product(w.store.size(), w.objects);
      hipLaunchKernelGGL(discover_edges, grid_for(tasks), dim3(block_size), 0,
                         0, device_stores.ptr, tasks, false,
                         device_locations.ptr, w.objects, w.vars, words,
                         current, delta, pending, chunk_indexed, chunks,
                         current_chunk_flags.ptr, device_static_offsets.ptr,
                         device_static_outgoing.ptr, device_dynamic_offsets.ptr,
                         device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                         device_hash_offsets.ptr, device_hash_capacities.ptr,
                         device_hash_slots.ptr);
      check(hipGetLastError(), "launch worklist store discovery");
    }
    if (timing)
      phase(timing->discovery_ms, true);
    if (bucketed) {
      check(hipMemset(device_bucket_counts.ptr, 0, 3 * sizeof(unsigned int)),
            "clear propagation bucket counts");
      hipLaunchKernelGGL(classify_compact_sources, grid_for(active_count),
                         dim3(block_size), 0, 0, active_nodes, active_count,
                         w.vars, chunks, words, compact_delta, dense_delta,
                         device_static_offsets.ptr, dynamic_degree.ptr,
                         tiny_limit, medium_limit, device_buckets.ptr,
                         device_bucket_counts.ptr);
      check(hipGetLastError(), "launch propagation bucket classification");
      unsigned int bucket_counts[3] = {};
      device_bucket_counts.download(bucket_counts, 3);
      if (static_cast<std::size_t>(bucket_counts[0]) + bucket_counts[1] +
              bucket_counts[2] != active_count)
        throw std::runtime_error("HIP propagation bucket lost an active source");
      if (timing) {
        for (unsigned int bucket = 0; bucket < 3; ++bucket)
          timing->bucket_sources[bucket] += bucket_counts[bucket];
        phase(timing->scheduling_ms);
      }
      for (unsigned int bucket = 0; bucket < 3; ++bucket) {
        if (!bucket_counts[bucket])
          continue;
        const unsigned int width = bucket == 0 ? 32 : bucket == 1 ? 64 : 256;
        hipLaunchKernelGGL(compact_propagate, dim3(bucket_counts[bucket]),
                           dim3(width), 0, 0,
                           device_buckets.ptr + static_cast<std::size_t>(bucket) * w.vars,
                           chunks, words, compact_delta, dense_delta,
                           device_static_offsets.ptr,
                           device_static_outgoing.ptr,
                           device_dynamic_offsets.ptr,
                           device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                           compact_pending.ptr, compact_allocation_failed.ptr);
        check(hipGetLastError(), "launch bucketed propagation");
      }
    } else if (compact) {
      hipLaunchKernelGGL(compact_propagate, dim3(active_count),
                         dim3(block_size), 0, 0, active_nodes, chunks, words,
                         compact_delta, dense_delta, device_static_offsets.ptr,
                         device_static_outgoing.ptr, device_dynamic_offsets.ptr,
                         device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                         compact_pending.ptr, compact_allocation_failed.ptr);
    } else {
      hipLaunchKernelGGL(propagate_active, dim3(active_count), dim3(block_size),
                         0, 0, active_nodes, words, delta, chunk_indexed, chunks,
                         delta_chunks, device_static_offsets.ptr,
                         device_static_outgoing.ptr, device_dynamic_offsets.ptr,
                         device_dynamic_outgoing.ptr, dynamic_degree.ptr,
                         pending);
    }
    check(hipGetLastError(), "launch worklist propagation");
    if (timing)
      phase(timing->propagation_ms, true);
    sample_compact_storage();
    if (compact) {
      hipLaunchKernelGGL(compact_find_delta, grid_for(chunk_slots),
                         dim3(block_size), 0, 0, chunk_slots, chunks,
                         compact_current.ptr, compact_pending.ptr,
                         dense_rows.ptr, words,
                         compact_next_delta, active_flags.ptr, next_active,
                         device_next_count.ptr, device_load_offsets.ptr,
                         device_store_offsets.ptr, next_indirect,
                         active_discovery ? device_next_count.ptr + 1 : nullptr,
                         compact_allocation_failed.ptr);
      check(hipGetLastError(), "launch compact delta detection");
      sample_compact_storage();
      hipLaunchKernelGGL(compact_free, grid_for(chunk_slots),
                         dim3(block_size), 0, 0, chunk_slots, compact_delta);
      check(hipGetLastError(), "launch old compact delta cleanup");
      if (adaptive_policy) {
        hipLaunchKernelGGL(free_dense_rows, grid_for(w.vars),
                           dim3(block_size), 0, 0, w.vars, dense_delta);
        check(hipGetLastError(), "launch old dense delta cleanup");
      }
    } else {
      hipLaunchKernelGGL(find_delta, grid_for(point_count), dim3(block_size), 0,
                         0, point_count, words, current, pending, next_delta,
                         active_flags.ptr, next_active, device_next_count.ptr,
                         chunk_indexed, chunks, current_chunk_flags.ptr,
                         next_chunks);
    }
    check(hipGetLastError(), "launch worklist delta detection");
    if (timing)
      phase(timing->delta_ms, true);
    run_conversion(next_active, w.vars, device_next_count.ptr,
                   compact_next_delta, dense_next_delta);
    sample_compact_storage();
    sample_peak();
    if (active_discovery) {
      unsigned int counts[2] = {0, 0};
      device_next_count.download(counts, 2);
      next_count = counts[0];
      indirect_count = counts[1];
    } else {
      device_next_count.download(&next_count, 1);
    }
    if (compact) {
      unsigned int failed = 0;
      compact_allocation_failed.download(&failed, 1);
      if (failed) {
        for (Word **directory : {compact_current.ptr, compact_pending.ptr,
                                 compact_delta_a.ptr, compact_delta_b.ptr}) {
          hipLaunchKernelGGL(compact_free, grid_for(chunk_slots),
                             dim3(block_size), 0, 0, chunk_slots, directory);
          check(hipGetLastError(), "launch failed compact allocation cleanup");
        }
        if (adaptive_policy) {
          for (Word **directory : {dense_rows.ptr, dense_delta_a.ptr,
                                   dense_delta_b.ptr}) {
            hipLaunchKernelGGL(free_dense_rows, grid_for(w.vars),
                               dim3(block_size), 0, 0, w.vars, directory);
            check(hipGetLastError(), "launch failed dense row cleanup");
          }
        }
        check(hipDeviceSynchronize(), "finish compact allocation cleanup");
        throw std::runtime_error("HIP compact chunk allocation failed");
      }
    }
    if (timing)
      phase(timing->active_readback_ms);
    if (next_count == 0)
      break;
    active_count = next_count;
    std::swap(active_nodes, next_active);
    if (active_discovery)
      std::swap(indirect_nodes, next_indirect);
    std::swap(delta, next_delta);
    if (compact)
      std::swap(compact_delta, compact_next_delta);
    if (adaptive_policy)
      std::swap(dense_delta, dense_next_delta);
    if (chunk_indexed)
      std::swap(delta_chunks, next_chunks);
  }

  if (compact) {
    DeviceBuffer<Word> dense_output(point_count);
    sample_compact_storage(product(point_count, sizeof(Word)));
    sample_peak();
    check(hipMemset(dense_output.ptr, 0, product(point_count, sizeof(Word))),
          "clear compact result matrix");
    hipLaunchKernelGGL(compact_materialize, grid_for(chunk_slots),
                       dim3(block_size), 0, 0, chunk_slots, chunks, words,
                       compact_current.ptr, dense_rows.ptr, dense_output.ptr);
    check(hipGetLastError(), "launch compact result materialization");
    dense_output.download(points.data(), point_count);
    sample_peak();
    hipLaunchKernelGGL(compact_free, grid_for(chunk_slots), dim3(block_size),
                       0, 0, chunk_slots, compact_current.ptr);
    check(hipGetLastError(), "launch compact current cleanup");
    hipLaunchKernelGGL(compact_free, grid_for(chunk_slots), dim3(block_size),
                       0, 0, chunk_slots, compact_next_delta);
    check(hipGetLastError(), "launch compact final delta cleanup");
    if (adaptive_policy) {
      hipLaunchKernelGGL(free_dense_rows, grid_for(w.vars), dim3(block_size),
                         0, 0, w.vars, dense_rows.ptr);
      check(hipGetLastError(), "launch adaptive dense row cleanup");
      hipLaunchKernelGGL(free_dense_rows, grid_for(w.vars), dim3(block_size),
                         0, 0, w.vars, dense_next_delta);
      check(hipGetLastError(), "launch final dense delta cleanup");
      unsigned int conversions = 0;
      unsigned long long bytes = 0;
      if (timing) {
        device_conversion_count.download(&conversions, 1);
        device_conversion_bytes.download(&bytes, 1);
        timing->conversions = conversions;
        timing->conversion_bytes = bytes;
      }
    }
  } else {
    check(hipMemcpy(points.data(), current, product(point_count, sizeof(Word)),
                    hipMemcpyDeviceToHost),
          "download worklist points-to sets");
  }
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

// Correctness-first GPU fixed point for the archived Andersen graphs.
// Dynamic load/store/HCD effects are evaluated from current points-to sets
// each epoch, so no quadratic dynamic-edge reservation is needed.
#include <hip/hip_runtime.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using Id = unsigned int;
using Word = unsigned long long;
struct Rule { Id src, dst, offset; };

namespace {
constexpr unsigned block_size = 256;

void check(hipError_t status, const char *action) {
  if (status != hipSuccess)
    throw std::runtime_error(std::string(action) + ": " + hipGetErrorString(status));
}

std::size_t product(std::size_t a, std::size_t b) {
  if (b && a > std::numeric_limits<std::size_t>::max() / b)
    throw std::overflow_error("graph dimensions overflow");
  return a * b;
}

dim3 grid(std::size_t tasks) {
  const auto blocks = (tasks + block_size - 1) / block_size;
  if (blocks > std::numeric_limits<unsigned>::max())
    throw std::overflow_error("HIP grid too large");
  return dim3(static_cast<unsigned>(blocks));
}

template <typename T> struct Buffer {
  T *ptr = nullptr;
  explicit Buffer(std::size_t count) {
    if (count) check(hipMalloc(&ptr, product(count, sizeof(T))), "hipMalloc");
  }
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;
  ~Buffer() { if (ptr) static_cast<void>(hipFree(ptr)); }
  void upload(const T *data, std::size_t count) {
    if (count) check(hipMemcpy(ptr, data, product(count, sizeof(T)),
                               hipMemcpyHostToDevice), "upload");
  }
  void download(T *data, std::size_t count) const {
    if (count) check(hipMemcpy(data, ptr, product(count, sizeof(T)),
                               hipMemcpyDeviceToHost), "download");
  }
};

__device__ void add(Word *next, std::size_t words, Id dst,
                    std::size_t word, Word value, unsigned *changed,
                    unsigned *dirty_next) {
  if (!value) return;
  const Word old = atomicOr(next + static_cast<std::size_t>(dst) * words + word,
                            value);
  if (value & ~old) {
    if (dirty_next) atomicExch(dirty_next + dst, 1U);
    atomicExch(changed, 1U);
  }
}

__global__ void copies(const Rule *rules, std::size_t count,
                       std::size_t words, const Word *current,
                       Word *next, const unsigned *dirty,
                       unsigned *dirty_next, unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  if (dirty && !dirty[rule.src]) return;
  const auto word = task % words;
  add(next, words, rule.dst, word,
      current[static_cast<std::size_t>(rule.src) * words + word], changed,
      dirty_next);
}

__global__ void geps(const Rule *rules, std::size_t count,
                     std::size_t words, Id objects, const Id *sizes,
                     const Word *current, Word *next, const unsigned *dirty,
                     unsigned *dirty_next, unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  if (dirty && !dirty[rule.src]) return;
  const auto word = task % words;
  Word bits = current[static_cast<std::size_t>(rule.src) * words + word];
  while (bits) {
    const auto object = static_cast<Id>(word * 64 + __ffsll(bits) - 1);
    bits &= bits - 1;
    if (object < objects && (rule.offset == 0 || sizes[object] > rule.offset)) {
      const auto shifted = object + rule.offset;
      add(next, words, rule.dst, shifted / 64,
          Word{1} << (shifted % 64), changed, dirty_next);
    }
  }
}

// One lane handles a 64-object slice of one pointer constraint. For each
// pointed-to object it merges the entire pointee row. This intentionally
// avoids allocating a dynamic edge matrix for large archived graphs.
__global__ void indirect(const Rule *rules, std::size_t count, int kind,
                         std::size_t words, Id objects, const Id *sizes,
                         bool archive_hcd, const Word *current,
                         Word *next, const unsigned *dirty,
                         unsigned *dirty_next, unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  const auto object_word = task % words;
  const Id pointer = kind == 3 ? rule.dst : rule.src;
  const bool pointer_dirty = !dirty || dirty[pointer] != 0;
  if (dirty && kind == 3 && !pointer_dirty && !dirty[rule.src]) return;
  Word bits = current[static_cast<std::size_t>(pointer) * words + object_word];
  while (bits) {
    const auto object = static_cast<Id>(object_word * 64 + __ffsll(bits) - 1);
    bits &= bits - 1;
    if (object >= objects) continue;
    if (kind == 6) {
      if (archive_hcd && object == 1) continue;
      if (dirty && !pointer_dirty && !dirty[rule.dst] && !dirty[object])
        continue;
      for (std::size_t word = 0; word < words; ++word) {
        add(next, words, object, word,
            current[static_cast<std::size_t>(rule.dst) * words + word], changed,
            dirty_next);
        add(next, words, rule.dst, word,
            current[static_cast<std::size_t>(object) * words + word], changed,
            dirty_next);
      }
    } else if (sizes[object] > rule.offset) {
      const Id location = object + rule.offset;
      if (kind == 3 && archive_hcd && location == 1) continue;
      if (dirty && kind == 2 && !pointer_dirty && !dirty[location]) continue;
      const Id source = kind == 2 ? location : rule.src;
      const Id destination = kind == 2 ? rule.dst : location;
      for (std::size_t word = 0; word < words; ++word)
        add(next, words, destination, word,
            current[static_cast<std::size_t>(source) * words + word], changed,
            dirty_next);
    }
  }
}

// In-place propagation. Atomic reads are required because other lanes may
// merge into the same row during this kernel. Every new bit marks its row for
// the next epoch, so an early read cannot lose a later update.
__device__ Word read_word(Word *points, std::size_t index) {
  return atomicOr(points + index, Word{0});
}

__device__ void add_active(Word *points, std::size_t words, Id dst,
                           std::size_t word, Word value, unsigned *dirty_next,
                           unsigned *changed) {
  if (!value) return;
  const Word old = atomicOr(points + static_cast<std::size_t>(dst) * words + word,
                            value);
  if (value & ~old) {
    if (dirty_next) atomicExch(dirty_next + dst, 1U);
    atomicExch(changed, 1U);
  }
}

__global__ void copies_active(const Rule *rules, std::size_t count,
                              std::size_t words, Word *points,
                              const unsigned *dirty, unsigned *dirty_next,
                              unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  if (dirty && !dirty[rule.src]) return;
  const auto word = task % words;
  add_active(points, words, rule.dst, word,
             read_word(points, static_cast<std::size_t>(rule.src) * words + word),
             dirty_next, changed);
}

__global__ void geps_active(const Rule *rules, std::size_t count,
                            std::size_t words, Id objects, const Id *sizes,
                            Word *points, const unsigned *dirty,
                            unsigned *dirty_next, unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  if (dirty && !dirty[rule.src]) return;
  const auto word = task % words;
  Word bits = read_word(points, static_cast<std::size_t>(rule.src) * words + word);
  while (bits) {
    const auto object = static_cast<Id>(word * 64 + __ffsll(bits) - 1);
    bits &= bits - 1;
    if (object < objects && (rule.offset == 0 || sizes[object] > rule.offset)) {
      const auto shifted = object + rule.offset;
      add_active(points, words, rule.dst, shifted / 64,
                 Word{1} << (shifted % 64), dirty_next, changed);
    }
  }
}

__global__ void indirect_active(const Rule *rules, std::size_t count, int kind,
                                std::size_t words, Id objects, const Id *sizes,
                                bool archive_hcd, Word *points,
                                const unsigned *dirty, unsigned *dirty_next,
                                unsigned *changed) {
  const auto task = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
  if (task >= count * words) return;
  const auto rule = rules[task / words];
  const auto object_word = task % words;
  const Id pointer = kind == 3 ? rule.dst : rule.src;
  const bool pointer_dirty = !dirty || dirty[pointer] != 0;
  if (dirty && kind == 3 && !pointer_dirty && !dirty[rule.src]) return;
  Word bits = read_word(points, static_cast<std::size_t>(pointer) * words + object_word);
  while (bits) {
    const auto object = static_cast<Id>(object_word * 64 + __ffsll(bits) - 1);
    bits &= bits - 1;
    if (object >= objects) continue;
    if (kind == 6) {
      if (archive_hcd && object == 1) continue;
      if (dirty && !pointer_dirty && !dirty[rule.dst] && !dirty[object])
        continue;
      for (std::size_t word = 0; word < words; ++word) {
        add_active(points, words, object, word,
                   read_word(points, static_cast<std::size_t>(rule.dst) * words + word),
                   dirty_next, changed);
        add_active(points, words, rule.dst, word,
                   read_word(points, static_cast<std::size_t>(object) * words + word),
                   dirty_next, changed);
      }
    } else if (sizes[object] > rule.offset) {
      const Id location = object + rule.offset;
      if (kind == 3 && archive_hcd && location == 1) continue;
      if (dirty && kind == 2 && !pointer_dirty && !dirty[location]) continue;
      const Id source = kind == 2 ? location : rule.src;
      const Id destination = kind == 2 ? rule.dst : location;
      for (std::size_t word = 0; word < words; ++word)
        add_active(points, words, destination, word,
                   read_word(points, static_cast<std::size_t>(source) * words + word),
                   dirty_next, changed);
    }
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3 || argc > 5) {
    std::cerr << "usage: pta_original_exact_hip graph.original solution.txt "
                 "[--profile] [--jacobi|--jacobi-dirty|--inplace]\n";
    return 2;
  }
  try {
    enum class Mode { active, jacobi, jacobi_dirty, inplace };
    bool profile = false;
    Mode mode = Mode::active;
    bool mode_selected = false;
    for (int arg = 3; arg < argc; ++arg) {
      const std::string option(argv[arg]);
      if (option == "--profile" && !profile) profile = true;
      else if (!mode_selected && option == "--jacobi")
        mode = Mode::jacobi, mode_selected = true;
      else if (!mode_selected && option == "--jacobi-dirty")
        mode = Mode::jacobi_dirty, mode_selected = true;
      else if (!mode_selected && option == "--inplace")
        mode = Mode::inplace, mode_selected = true;
      else throw std::runtime_error("unknown or repeated option: " + option);
    }
    const bool inplace = mode == Mode::active || mode == Mode::inplace;
    const bool filter_dirty = mode == Mode::active || mode == Mode::jacobi_dirty;
    double phases[7] = {};
    auto timed = [&](int phase, auto operation) {
      if (!profile) { operation(); return; }
      const auto begin = std::chrono::steady_clock::now();
      operation();
      check(hipDeviceSynchronize(), "synchronize profile phase");
      phases[phase] += std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - begin).count();
    };
    std::ifstream input(argv[1]);
    if (!input) throw std::runtime_error("cannot open graph");
    std::string version;
    Id vars, objects;
    if (!(input >> version >> vars >> objects) ||
        (version != "original-v1" && version != "original-hcd-v1") ||
        objects > vars || !objects)
      throw std::runtime_error("invalid graph header");
    const bool archive_hcd = version == "original-hcd-v1";
    std::vector<Id> sizes(objects);
    for (auto &size : sizes)
      if (!(input >> size)) throw std::runtime_error("truncated sizes");
    std::vector<Rule> copy, gep, load, store, hcd;
    const std::size_t words = (static_cast<std::size_t>(objects) + 63) / 64;
    const std::size_t slots = product(vars, words);
    std::vector<Word> points(slots, 0);
    std::vector<unsigned> initial_dirty(filter_dirty ? vars : 0, 0);
    Id kind, src, dst, offset;
    while (input >> kind >> src >> dst >> offset) {
      if (kind > 6 || src >= vars || dst >= vars)
        throw std::runtime_error("invalid constraint");
      const Rule rule{src, dst, offset};
      switch (kind) {
      case 0:
        if (src >= objects || offset) throw std::runtime_error("invalid address");
        points[static_cast<std::size_t>(dst) * words + src / 64] |=
            Word{1} << (src % 64);
        if (filter_dirty) initial_dirty[dst] = 1;
        break;
      case 1:
        if (offset) throw std::runtime_error("invalid copy offset");
        copy.push_back(rule); break;
      case 2: load.push_back(rule); break;
      case 3: store.push_back(rule); break;
      case 4: gep.push_back(rule); break;
      case 5:
        copy.push_back(rule);
        copy.push_back({dst, src, 0});
        break;
      case 6: hcd.push_back(rule); break;
      }
    }
    if (!input.eof()) throw std::runtime_error("malformed constraint");
    std::size_t free_bytes = 0, total_bytes = 0;
    check(hipMemGetInfo(&free_bytes, &total_bytes), "query GPU memory");
    const auto matrix_bytes = product(slots, sizeof(Word));
    if (matrix_bytes > free_bytes / (inplace ? 1 : 2))
      throw std::runtime_error("dense points-to matrices exceed free GPU memory");
    const auto start = std::chrono::steady_clock::now();
    Buffer<Word> a(slots), b(inplace ? 0 : slots);
    Buffer<unsigned> dirty(filter_dirty ? vars : 0),
                     dirty_next(filter_dirty ? vars : 0);
    Buffer<Id> device_sizes(sizes.size());
    Buffer<Rule> device_copy(copy.size()), device_gep(gep.size()),
                 device_load(load.size()), device_store(store.size()),
                 device_hcd(hcd.size());
    a.upload(points.data(), slots);
    if (filter_dirty) dirty.upload(initial_dirty.data(), vars);
    device_sizes.upload(sizes.data(), sizes.size());
    device_copy.upload(copy.data(), copy.size());
    device_gep.upload(gep.data(), gep.size());
    device_load.upload(load.data(), load.size());
    device_store.upload(store.data(), store.size());
    device_hcd.upload(hcd.data(), hcd.size());
    Word *current = a.ptr, *next = b.ptr;
    unsigned *current_dirty = dirty.ptr, *next_dirty = dirty_next.ptr;
    Buffer<unsigned> device_changed(1);
    const auto gpu_buffer_bytes = matrix_bytes * (inplace ? 1 : 2) +
        product(filter_dirty ? 2 * static_cast<std::size_t>(vars) : 0,
                sizeof(unsigned)) +
        product(sizes.size(), sizeof(Id)) +
        product(copy.size() + gep.size() + load.size() + store.size() +
                hcd.size(), sizeof(Rule)) + sizeof(unsigned);
    std::size_t free_after_upload = 0, total_after_upload = 0;
    check(hipMemGetInfo(&free_after_upload, &total_after_upload),
          "query GPU memory after upload");
    std::size_t epochs = 0;
    for (;;) {
      ++epochs;
      timed(0, [&] {
        if (filter_dirty)
          check(hipMemset(next_dirty, 0, product(vars, sizeof(unsigned))),
                "clear next dirty nodes");
        if (!inplace)
          check(hipMemcpy(next, current, matrix_bytes, hipMemcpyDeviceToDevice),
                "copy points-to matrix");
      });
      check(hipMemset(device_changed.ptr, 0, sizeof(unsigned)), "clear change flag");
      timed(1, [&] { if (!copy.empty()) {
        if (inplace)
          hipLaunchKernelGGL(copies_active, grid(product(copy.size(), words)),
                             dim3(block_size), 0, 0, device_copy.ptr, copy.size(),
                             words, current, current_dirty, next_dirty,
                             device_changed.ptr);
        else
          hipLaunchKernelGGL(copies, grid(product(copy.size(), words)),
                             dim3(block_size), 0, 0, device_copy.ptr, copy.size(),
                             words, current, next, current_dirty, next_dirty,
                             device_changed.ptr);
        check(hipGetLastError(), "launch copy rules");
      } });
      timed(2, [&] { if (!gep.empty()) {
        if (inplace)
          hipLaunchKernelGGL(geps_active, grid(product(gep.size(), words)),
                             dim3(block_size), 0, 0, device_gep.ptr, gep.size(),
                             words, objects, device_sizes.ptr, current,
                             current_dirty, next_dirty, device_changed.ptr);
        else
          hipLaunchKernelGGL(geps, grid(product(gep.size(), words)),
                             dim3(block_size), 0, 0, device_gep.ptr, gep.size(),
                             words, objects, device_sizes.ptr, current, next,
                             current_dirty, next_dirty,
                             device_changed.ptr);
        check(hipGetLastError(), "launch GEP rules");
      } });
      auto launch_indirect = [&](const std::vector<Rule> &rules,
                                 const Buffer<Rule> &buffer, int selected) {
        if (rules.empty()) return;
        if (inplace)
          hipLaunchKernelGGL(indirect_active, grid(product(rules.size(), words)),
                             dim3(block_size), 0, 0, buffer.ptr, rules.size(),
                             selected, words, objects, device_sizes.ptr,
                             archive_hcd, current, current_dirty, next_dirty,
                             device_changed.ptr);
        else
          hipLaunchKernelGGL(indirect, grid(product(rules.size(), words)),
                             dim3(block_size), 0, 0, buffer.ptr, rules.size(),
                             selected, words, objects, device_sizes.ptr,
                             archive_hcd, current, next, current_dirty,
                             next_dirty, device_changed.ptr);
        check(hipGetLastError(), "launch indirect rules");
      };
      timed(3, [&] { launch_indirect(load, device_load, 2); });
      timed(4, [&] { launch_indirect(store, device_store, 3); });
      timed(5, [&] { launch_indirect(hcd, device_hcd, 6); });
      unsigned changed = 0;
      timed(6, [&] { device_changed.download(&changed, 1); });
      if (!changed) break;
      if (filter_dirty) std::swap(current_dirty, next_dirty);
      if (!inplace) std::swap(current, next);
    }
    const auto solved = std::chrono::steady_clock::now();
    std::size_t free_after_solve = 0, total_after_solve = 0;
    check(hipMemGetInfo(&free_after_solve, &total_after_solve),
          "query GPU memory after solve");
    const auto least_free = std::min(free_after_upload, free_after_solve);
    std::cerr << "variables=" << vars << " objects=" << objects
              << " epochs=" << epochs
              << " solve_ms="
              << std::chrono::duration<double, std::milli>(solved - start).count()
              << " free_gpu_bytes=" << free_bytes
              << " gpu_buffer_bytes=" << gpu_buffer_bytes
              << " gpu_observed_delta_bytes="
              << (free_bytes > least_free ? free_bytes - least_free : 0)
              << " mode=" << (mode == Mode::active ? "active"
                                : mode == Mode::jacobi ? "jacobi"
                                : mode == Mode::jacobi_dirty ? "jacobi_dirty"
                                : "inplace") << '\n';
    if (profile) {
      constexpr const char *names[] = {"matrix_copy", "copy", "gep", "load",
                                        "store", "hcd", "changed_readback"};
      for (int phase = 0; phase < 7; ++phase)
        std::cerr << "profile_" << names[phase] << "_ms=" << phases[phase] << '\n';
    }
    if (std::string(argv[2]) == "-") return 0;
    check(hipMemcpy(points.data(), current, matrix_bytes, hipMemcpyDeviceToHost),
          "download solution");
    std::ofstream output(argv[2]);
    if (!output) throw std::runtime_error("cannot open solution output");
    output << vars << '\n';
    std::size_t facts = 0;
    for (Id node = 0; node < vars; ++node) {
      output << node << ':';
      for (std::size_t word = 0; word < words; ++word) {
        Word bits = points[static_cast<std::size_t>(node) * words + word];
        while (bits) {
          const auto object = word * 64 + std::countr_zero(bits);
          if (object < objects) { output << ' ' << object; ++facts; }
          bits &= bits - 1;
        }
      }
      output << '\n';
    }
    std::cerr << "facts=" << facts << '\n';
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

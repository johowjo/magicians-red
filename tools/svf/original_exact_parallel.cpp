// Multicore worklist for the archived Andersen graphs. Each node lock owns
// its points-to row, pending facts, and outgoing dynamic edges.
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

using Id = unsigned int;
using Word = std::uint64_t;
struct Shift { Id dst, offset; };
using Contribution = std::pair<std::size_t, Word>;

int main(int argc, char **argv) {
  if (argc != 5 || std::string(argv[3]) != "--threads") {
    std::cerr << "usage: pta_original_exact_parallel graph.original solution.txt --threads N\n";
    return 2;
  }
  try {
    const auto requested = std::stoul(argv[4]);
    if (!requested || requested > std::numeric_limits<unsigned>::max())
      throw std::runtime_error("thread count out of range");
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
    std::vector<std::vector<Id>> copy(vars), hcd(vars);
    std::vector<std::vector<Shift>> loads(vars), stores(vars), geps(vars);
    std::vector<std::pair<Id, Id>> seeds;
    Id kind, src, dst, offset;
    while (input >> kind >> src >> dst >> offset) {
      if (kind > 6 || src >= vars || dst >= vars)
        throw std::runtime_error("invalid constraint");
      switch (kind) {
      case 0:
        if (src >= objects || offset) throw std::runtime_error("invalid address");
        seeds.emplace_back(dst, src); break;
      case 1:
        if (offset) throw std::runtime_error("invalid copy offset");
        copy[src].push_back(dst); break;
      case 2: loads[src].push_back({dst, offset}); break;
      case 3: stores[dst].push_back({src, offset}); break;
      case 4: geps[src].push_back({dst, offset}); break;
      case 5:
        copy[src].push_back(dst);
        copy[dst].push_back(src);
        break;
      case 6: hcd[src].push_back(dst); break;
      }
    }
    if (!input.eof()) throw std::runtime_error("malformed constraint");

    const auto start = std::chrono::steady_clock::now();
    const std::size_t words = (static_cast<std::size_t>(objects) + 63) / 64;
    if (static_cast<std::size_t>(vars) >
        std::vector<Word>().max_size() / words)
      throw std::runtime_error("points-to matrix too large");
    std::vector<Word> present(static_cast<std::size_t>(vars) * words);
    std::vector<std::unordered_set<Id>> edge_set(vars);
    std::vector<std::vector<Id>> pending(vars);
    std::vector<unsigned char> queued(vars);
    std::vector<std::mutex> node_mutex(vars);
    std::deque<Id> queue;
    std::mutex queue_mutex;
    std::condition_variable available;
    std::size_t working = 0;
    bool done = false;
    std::atomic<std::size_t> facts{0}, dynamic_edges{0};

    // Contributions are batched so a destination is locked once per edge.
    auto merge = [&](Id node, const auto &contributions) {
      bool enqueue = false;
      {
        std::lock_guard lock(node_mutex[node]);
        for (const auto &[word_index, value] : contributions) {
          auto &word = present[static_cast<std::size_t>(node) * words + word_index];
          Word added = value & ~word;
          if (!added) continue;
          word |= added;
          while (added) {
            const Id object = static_cast<Id>(word_index * 64 +
                                              std::countr_zero(added));
            if (object < objects) {
              pending[node].push_back(object);
              facts.fetch_add(1, std::memory_order_relaxed);
            }
            added &= added - 1;
          }
        }
        if (!pending[node].empty() && !queued[node]) {
          queued[node] = 1;
          enqueue = true;
        }
        if (enqueue) {
          std::lock_guard queue_lock(queue_mutex);
          queue.push_back(node);
        }
      }
      if (enqueue) available.notify_one();
    };
    auto add_fact = [&](Id node, Id object) {
      if (object >= objects) throw std::runtime_error("object out of range");
      const std::array<Contribution, 1> bit{{
          {object / 64, Word{1} << (object % 64)}}};
      merge(node, bit);
    };
    auto add_edge = [&](Id source, Id destination) {
      std::vector<Contribution> snapshot;
      {
        std::lock_guard lock(node_mutex[source]);
        if (!edge_set[source].insert(destination).second) return;
        copy[source].push_back(destination);
        const auto row = static_cast<std::size_t>(source) * words;
        for (std::size_t word = 0; word < words; ++word)
          if (present[row + word])
            snapshot.emplace_back(word, present[row + word]);
      }
      dynamic_edges.fetch_add(1, std::memory_order_relaxed);
      merge(destination, snapshot);
    };

    for (const auto &[node, object] : seeds) add_fact(node, object);
    if (queue.empty()) done = true;
    const auto threads = std::min<std::size_t>(requested, vars);
    auto worker = [&] {
      std::vector<Word> delta_words(words);
      std::vector<std::size_t> touched;
      std::vector<Contribution> contributions;
      for (;;) {
        Id node;
        {
          std::unique_lock lock(queue_mutex);
          available.wait(lock, [&] { return done || !queue.empty(); });
          if (done && queue.empty()) return;
          node = queue.front();
          queue.pop_front();
          ++working;
        }
        std::vector<Id> delta;
        {
          std::lock_guard lock(node_mutex[node]);
          delta = std::move(pending[node]);
          pending[node].clear();
          queued[node] = 0;
        }
        for (Id object : delta) {
          for (Id y : hcd[node]) {
            if (archive_hcd && object == 1) continue;
            add_edge(y, object);
            add_edge(object, y);
          }
          for (const auto [destination, shift] : geps[node])
            if (shift == 0 || sizes[object] > shift)
              add_fact(destination, object + shift);
          for (const auto [destination, shift] : loads[node])
            if (sizes[object] > shift)
              add_edge(object + shift, destination);
          for (const auto [source, shift] : stores[node])
            if (sizes[object] > shift &&
                !(archive_hcd && object + shift == 1))
              add_edge(source, object + shift);
        }
        for (Id object : delta) {
          const auto word = static_cast<std::size_t>(object) / 64;
          if (!delta_words[word]) touched.push_back(word);
          delta_words[word] |= Word{1} << (object % 64);
        }
        contributions.clear();
        for (std::size_t word : touched) {
          contributions.emplace_back(word, delta_words[word]);
          delta_words[word] = 0;
        }
        touched.clear();
        std::vector<Id> outgoing;
        {
          std::lock_guard lock(node_mutex[node]);
          outgoing = copy[node];
        }
        for (Id destination : outgoing) merge(destination, contributions);
        {
          std::lock_guard lock(queue_mutex);
          --working;
          if (queue.empty() && working == 0) {
            done = true;
            available.notify_all();
          }
        }
      }
    };
    std::vector<std::thread> pool;
    for (std::size_t thread = 1; thread < threads; ++thread)
      pool.emplace_back(worker);
    worker();
    for (auto &thread : pool) thread.join();

    const auto solved = std::chrono::steady_clock::now();
    std::cerr << "variables=" << vars << " objects=" << objects
              << " facts=" << facts.load() << " dynamic_edges="
              << dynamic_edges.load() << " threads=" << threads
              << " solve_ms="
              << std::chrono::duration<double, std::milli>(solved-start).count()
              << '\n';
    if (std::string(argv[2]) == "-") return 0;
    std::ofstream output(argv[2]);
    if (!output) throw std::runtime_error("cannot open solution output");
    output << vars << '\n';
    for (Id node = 0; node < vars; ++node) {
      output << node << ':';
      for (std::size_t word = 0; word < words; ++word) {
        auto bits = present[static_cast<std::size_t>(node) * words + word];
        while (bits) {
          const auto object = word * 64 + std::countr_zero(bits);
          if (object < objects) output << ' ' << object;
          bits &= bits - 1;
        }
      }
      output << '\n';
    }
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

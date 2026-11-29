// Sparse, exact Andersen baseline for the archived raw graph format.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

using Id = unsigned int;
struct Shift { Id dst, offset; };

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "usage: original_exact graph.original solution.txt\n";
    return 2;
  }
  try {
    std::ifstream input(argv[1]);
    if (!input) throw std::runtime_error("cannot open graph");
    std::string version;
    Id vars, objects;
    if (!(input >> version >> vars >> objects) ||
        (version != "original-v1" && version != "original-hcd-v1") ||
        objects > vars) throw std::runtime_error("invalid graph header");
    const bool archive_hcd = version == "original-hcd-v1";
    std::vector<Id> sizes(objects);
    for (auto &size : sizes)
      if (!(input >> size)) throw std::runtime_error("truncated sizes");
    std::vector<std::vector<Id>> copy(vars);
    std::vector<std::vector<Shift>> loads(vars), stores(vars), geps(vars);
    std::vector<std::vector<Id>> hcd(vars);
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
    if (words && static_cast<std::size_t>(vars) >
                     std::vector<std::uint64_t>().max_size() / words)
      throw std::runtime_error("points-to matrix too large");
    std::vector<std::uint64_t> present(static_cast<std::size_t>(vars) * words);
    std::vector<std::unordered_set<Id>> edge_set(vars);
    std::vector<std::vector<Id>> pending(vars);
    std::deque<Id> queue;
    std::vector<unsigned char> queued(vars);
    std::size_t facts = 0, dynamic_edges = 0;
    auto add_bits = [&](Id node, std::size_t word_index, std::uint64_t bits) {
      auto &word = present[static_cast<std::size_t>(node) * words + word_index];
      bits &= ~word;
      if (!bits) return;
      word |= bits;
      if (!queued[node]) { queued[node] = 1; queue.push_back(node); }
      while (bits) {
        const auto bit = std::countr_zero(bits);
        const Id object = static_cast<Id>(word_index * 64 + bit);
        if (object < objects) { pending[node].push_back(object); ++facts; }
        bits &= bits - 1;
      }
    };
    auto add_fact = [&](Id node, Id object) {
      if (object >= objects) throw std::runtime_error("object out of range");
      add_bits(node, object / 64, std::uint64_t{1} << (object % 64));
    };
    auto add_edge = [&](Id source, Id destination) {
      if (edge_set[source].insert(destination).second) {
        copy[source].push_back(destination);
        ++dynamic_edges;
        const auto row = static_cast<std::size_t>(source) * words;
        for (std::size_t word = 0; word < words; ++word)
          add_bits(destination, word, present[row + word]);
      }
    };
    std::vector<std::uint64_t> delta_words(words);
    std::vector<std::size_t> touched_words;
    for (auto [node, object] : seeds) add_fact(node, object);
    while (!queue.empty()) {
      const Id node = queue.front(); queue.pop_front(); queued[node] = 0;
      auto delta = std::move(pending[node]); pending[node].clear();
      for (Id object : delta) {
        for (Id y : hcd[node]) {
          // In the archived post-HCD answers, object 1 remains a sentinel:
          // it is not merged into the equivalence class induced by pts(node).
          if (archive_hcd && object == 1) continue;
          add_edge(y, object);
          add_edge(object, y);
        }
        for (auto [dst, offset] : geps[node])
          if (offset == 0 || (object < objects && sizes[object] > offset))
            add_fact(dst, object + offset);
        for (auto [dst, offset] : loads[node])
          if (object < objects && sizes[object] > offset)
            add_edge(object + offset, dst);
        for (auto [source, offset] : stores[node])
          // The same sentinel is not a writable memory location.
          if (object < objects && sizes[object] > offset &&
              !(archive_hcd && object + offset == 1))
            add_edge(source, object + offset);
      }
      for (Id object : delta) {
        const auto word = static_cast<std::size_t>(object) / 64;
        if (!delta_words[word]) touched_words.push_back(word);
        delta_words[word] |= std::uint64_t{1} << (object % 64);
      }
      for (Id dst : copy[node])
        for (std::size_t word : touched_words)
          add_bits(dst, word, delta_words[word]);
      for (std::size_t word : touched_words) delta_words[word] = 0;
      touched_words.clear();
    }
    const auto solved = std::chrono::steady_clock::now();
    std::cerr << "variables=" << vars << " objects=" << objects
              << " facts=" << facts << " dynamic_edges=" << dynamic_edges
              << " solve_ms=" << std::chrono::duration<double, std::milli>(solved-start).count()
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

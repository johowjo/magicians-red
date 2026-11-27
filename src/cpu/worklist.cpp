#include "pta/solver.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <deque>
#include <unordered_set>
#include <vector>

namespace pta {
Result solve_worklist(const Workload &w) {
  const std::size_t words = w.objects / 64 + (w.objects % 64 != 0);
  std::vector<std::vector<std::uint64_t>> points(
      w.vars, std::vector<std::uint64_t>(words));
  std::vector<std::vector<std::uint64_t>> pending(
      w.vars, std::vector<std::uint64_t>(words));
  std::vector<std::vector<Node>> edges(w.vars), loads(w.vars), stores(w.vars);
  std::vector<std::unordered_set<Node>> edge_set(w.vars);
  std::vector<bool> queued(w.vars);
  std::deque<Node> queue;
  std::vector<std::uint64_t> delta(words);

  auto enqueue = [&](Node node) {
    if (!queued[node]) {
      queued[node] = true;
      queue.push_back(node);
    }
  };
  auto add_words = [&](Node dst, const std::vector<std::uint64_t> &source) {
    bool changed = false;
    for (std::size_t i = 0; i < words; ++i) {
      const auto added = source[i] & ~points[dst][i];
      if (added != 0) {
        points[dst][i] |= added;
        pending[dst][i] |= added;
        changed = true;
      }
    }
    if (changed)
      enqueue(dst);
  };
  auto add_edge = [&](Node src, Node dst) {
    if (edge_set[src].insert(dst).second) {
      edges[src].push_back(dst);
      // A late edge must propagate all facts already known at its source.
      add_words(dst, points[src]);
    }
  };

  for (auto p : w.copy)
    add_edge(p.first, p.second);
  for (auto p : w.load)
    loads[p.first].push_back(p.second);
  for (auto p : w.store)
    stores[p.first].push_back(p.second);
  for (auto p : w.addr) {
    const std::size_t word = p.second / 64;
    const std::uint64_t bit = std::uint64_t{1} << (p.second % 64);
    if ((points[p.first][word] & bit) == 0) {
      points[p.first][word] |= bit;
      pending[p.first][word] |= bit;
      enqueue(p.first);
    }
  }

  while (!queue.empty()) {
    const Node src = queue.front();
    queue.pop_front();
    queued[src] = false;
    std::copy(pending[src].begin(), pending[src].end(), delta.begin());
    std::fill(pending[src].begin(), pending[src].end(), 0);

    for (std::size_t i = 0; i < words; ++i) {
      auto bits = delta[i];
      while (bits != 0) {
        const Object object = i * 64 + std::countr_zero(bits);
        bits &= bits - 1;
        for (Node dst : loads[src])
          add_edge(w.locations[object], dst);
        for (Node source : stores[src])
          add_edge(source, w.locations[object]);
      }
    }
    // Only new facts traverse old edges. Newly created edges receive the
    // complete source set in add_edge above.
    for (Node dst : edges[src])
      add_words(dst, delta);
  }

  Result result{std::vector<std::set<Object>>(w.vars),
                std::vector<std::set<Node>>(w.vars)};
  for (Node node = 0; node < w.vars; ++node) {
    result.edges[node].insert(edges[node].begin(), edges[node].end());
    for (std::size_t i = 0; i < words; ++i) {
      auto bits = points[node][i];
      while (bits != 0) {
        result.points_to[node].insert(i * 64 + std::countr_zero(bits));
        bits &= bits - 1;
      }
    }
  }
  return result;
}
} // namespace pta

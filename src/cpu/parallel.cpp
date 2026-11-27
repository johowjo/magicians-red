#include "pta/solver.hpp"

#include <algorithm>
#include <bit>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

namespace pta {
namespace {
using Word = std::uint64_t;

// Workers persist across fixed-point rounds. Each round assigns a disjoint
// range of destinations to every worker, including the calling thread.
class Workers {
public:
  explicit Workers(std::size_t count) : count_(count) {
    for (std::size_t id = 1; id < count_; ++id)
      threads_.emplace_back([this, id] { work(id); });
  }
  Workers(const Workers &) = delete;
  Workers &operator=(const Workers &) = delete;
  ~Workers() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    ready_.notify_all();
    for (auto &thread : threads_)
      thread.join();
  }

  void run(std::function<void(std::size_t)> job) {
    {
      std::lock_guard lock(mutex_);
      job_ = std::move(job);
      completed_ = 0;
      ++generation_;
    }
    ready_.notify_all();
    job_(0);
    std::unique_lock lock(mutex_);
    finished_.wait(lock, [&] { return completed_ == threads_.size(); });
  }

private:
  void work(std::size_t id) {
    std::unique_lock lock(mutex_);
    std::size_t seen = 0;
    for (;;) {
      ready_.wait(lock, [&] { return stopping_ || generation_ != seen; });
      if (stopping_)
        return;
      seen = generation_;
      lock.unlock();
      job_(id);
      lock.lock();
      ++completed_;
      finished_.notify_one();
    }
  }

  std::size_t count_;
  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::condition_variable ready_, finished_;
  std::function<void(std::size_t)> job_;
  std::size_t generation_ = 0, completed_ = 0;
  bool stopping_ = false;
};

struct Task {
  Node source;
  bool full_set;
};
} // namespace

Result solve_parallel(const Workload &w, std::size_t threads) {
  Result result{std::vector<std::set<Object>>(w.vars),
                std::vector<std::set<Node>>(w.vars)};
  if (w.vars == 0)
    return result;
  const std::size_t words = w.objects / 64 + (w.objects % 64 != 0);
  if (words != 0 && w.vars > std::numeric_limits<std::size_t>::max() / words)
    throw std::overflow_error("parallel points-to dimensions overflow");
  if (threads == 0)
    threads = std::thread::hardware_concurrency();
  threads = std::max<std::size_t>(1, std::min(threads, w.vars));

  std::vector<std::vector<Word>> current(w.vars, std::vector<Word>(words));
  std::vector<std::vector<Word>> next(w.vars, std::vector<Word>(words));
  std::vector<std::vector<Word>> delta(w.vars, std::vector<Word>(words));
  std::vector<std::vector<Word>> next_delta(w.vars, std::vector<Word>(words));
  std::vector<std::vector<Node>> outgoing(w.vars), loads(w.vars),
      stores(w.vars);
  std::vector<std::unordered_set<Node>> edge_set(w.vars);
  std::vector<std::vector<Task>> tasks(w.vars);
  std::vector<unsigned char> active(w.vars, 0), next_active(w.vars, 0);

  auto add_edge = [&](Node source, Node destination, bool propagate_full) {
    if (edge_set[source].insert(destination).second) {
      outgoing[source].push_back(destination);
      if (propagate_full)
        tasks[destination].push_back({source, true});
    }
  };
  for (auto pair : w.copy)
    add_edge(pair.first, pair.second, false);
  for (auto pair : w.load)
    loads[pair.first].push_back(pair.second);
  for (auto pair : w.store)
    stores[pair.first].push_back(pair.second);
  for (auto pair : w.addr) {
    const auto word = pair.second / 64;
    const Word bit = Word{1} << (pair.second % 64);
    current[pair.first][word] |= bit;
    delta[pair.first][word] |= bit;
    active[pair.first] = 1;
  }

  Workers workers(threads);
  while (std::any_of(active.begin(), active.end(),
                     [](unsigned char value) { return value != 0; })) {
    for (auto &destination_tasks : tasks)
      destination_tasks.clear();
    // Existing edges receive only newly discovered facts.
    for (Node source = 0; source < w.vars; ++source)
      if (active[source])
        for (Node destination : outgoing[source])
          tasks[destination].push_back({source, false});

    // New edges receive the source's complete current set. Discovery uses
    // pointer-node deltas; all older objects were handled in earlier rounds.
    for (Node pointer = 0; pointer < w.vars; ++pointer) {
      if (!active[pointer])
        continue;
      for (std::size_t word = 0; word < words; ++word) {
        Word bits = delta[pointer][word];
        while (bits != 0) {
          const Object object = word * 64 + std::countr_zero(bits);
          bits &= bits - 1;
          for (Node destination : loads[pointer])
            add_edge(w.locations[object], destination, true);
          for (Node source : stores[pointer])
            add_edge(source, w.locations[object], true);
        }
      }
    }

    workers.run([&](std::size_t worker) {
      const Node begin = w.vars * worker / threads;
      const Node end = w.vars * (worker + 1) / threads;
      for (Node destination = begin; destination < end; ++destination) {
        std::copy(current[destination].begin(), current[destination].end(),
                  next[destination].begin());
        for (const Task task : tasks[destination]) {
          const auto &source =
              task.full_set ? current[task.source] : delta[task.source];
          for (std::size_t word = 0; word < words; ++word)
            next[destination][word] |= source[word];
        }
        unsigned char changed = 0;
        for (std::size_t word = 0; word < words; ++word) {
          next_delta[destination][word] =
              next[destination][word] & ~current[destination][word];
          changed |= next_delta[destination][word] != 0;
        }
        next_active[destination] = changed;
      }
    });
    current.swap(next);
    delta.swap(next_delta);
    active.swap(next_active);
  }

  for (Node source = 0; source < w.vars; ++source) {
    result.edges[source].insert(outgoing[source].begin(),
                                outgoing[source].end());
    for (std::size_t word = 0; word < words; ++word) {
      Word bits = current[source][word];
      while (bits != 0) {
        result.points_to[source].insert(word * 64 + std::countr_zero(bits));
        bits &= bits - 1;
      }
    }
  }
  return result;
}
} // namespace pta

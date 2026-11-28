#include "pta/solver.hpp"
#include "random_workload.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
void compare(const pta::Workload &workload, const std::string &label) {
  const auto expected = pta::solve_reference(workload);
  auto check = [&](const pta::Result &actual, const char *variant) {
    std::string error;
    if (!pta::verify_fixed_point(workload, actual, &error))
      throw std::runtime_error(label + " " + variant +
                               ": HIP fixed-point check failed: " + error);
    if (expected.points_to != actual.points_to ||
        expected.edges != actual.edges)
      throw std::runtime_error(label + " " + variant +
                               ": HIP result differs from reference");
  };
  check(pta::solve_hip_dense(workload), "dense");
  check(pta::solve_hip_worklist(workload), "worklist");
  check(pta::solve_hip_worklist_chunk_indexed(workload), "chunk-indexed worklist");
  check(pta::solve_hip_worklist_compact(workload), "compact worklist");
  check(pta::solve_hip_worklist_compact_active(workload),
        "compact active discovery");
  check(pta::solve_hip_worklist_compact_bucketed(workload),
        "compact task buckets");
  check(pta::solve_hip_worklist_adaptive(
            workload, pta::HipRepresentationPolicy::cardinality),
        "adaptive cardinality worklist");
  check(pta::solve_hip_worklist_adaptive(
            workload, pta::HipRepresentationPolicy::occupancy),
        "adaptive occupancy worklist");
  check(pta::solve_hip_worklist_adaptive_active(
            workload, pta::HipRepresentationPolicy::occupancy),
        "adaptive occupancy active discovery");
  check(pta::solve_hip_worklist_adaptive_active(
            workload, pta::HipRepresentationPolicy::cardinality),
        "adaptive cardinality active discovery");
  check(pta::solve_hip_worklist_adaptive_bucketed(
            workload, pta::HipRepresentationPolicy::cardinality),
        "adaptive cardinality task buckets");
}

void compare_text(const char *text, const char *label) {
  std::istringstream input(text);
  compare(pta::parse(input), label);
}
} // namespace

int main() {
  try {
    compare_text("pta-v1\nvars 0\nobjects 0\n", "empty graph");
    compare_text("pta-v1\nvars 2\nobjects 0\ncopy 0 1\n", "no objects");
    compare_text("pta-v1\nvars 3\nobjects 1\nlocation 0 2\naddr 0 0\n"
                 "copy 0 1\ncopy 1 0\ncopy 0 1\ncopy 2 2\n",
                 "copy cycle and duplicates");
    compare_text("pta-v1\nvars 5\nobjects 2\nlocation 0 2\n"
                 "location 1 3\naddr 0 0\naddr 2 1\nload 0 4\n"
                 "store 0 1\n",
                 "load and store");
    compare_text("pta-v1\nvars 4\nobjects 2\nlocation 0 2\n"
                 "location 1 3\naddr 0 0\naddr 2 1\ncopy 2 3\n"
                 "load 0 3\n",
                 "late dynamic edge");
    compare_text("pta-v1\nvars 6\nobjects 2\nlocation 0 4\n"
                 "location 1 5\naddr 0 0\naddr 1 0\naddr 4 1\n"
                 "copy 4 2\nload 0 2\nload 1 2\n"
                 "load 0 3\nload 1 3\nstore 0 1\nstore 1 1\n",
                 "concurrent duplicate dynamic and static edges");
    std::ostringstream multiword;
    multiword << "pta-v1\nvars 3\nobjects 130\ncopy 0 1\n";
    for (std::size_t object = 0; object < 130; ++object)
      multiword << "location " << object << " 2\naddr 0 " << object
                << '\n';
    std::istringstream multiword_input(multiword.str());
    compare(pta::parse(multiword_input), "concurrent multiword queue insert");

    std::ostringstream promotion;
    promotion << "pta-v1\nvars 4\nobjects 512\nload 0 2\n";
    for (std::size_t object = 0; object < 512; ++object) {
      promotion << "location " << object << " 1\n";
      if (object % 2 == 0)
        promotion << "addr 0 " << object << "\naddr 1 " << object
                  << '\n';
    }
    std::istringstream promotion_input(promotion.str());
    const auto promotion_workload = pta::parse(promotion_input);
    compare(promotion_workload, "dense promotion with dynamic backfill");
    for (const auto policy : {pta::HipRepresentationPolicy::cardinality,
                              pta::HipRepresentationPolicy::occupancy}) {
      pta::HipWorklistTiming timing;
      static_cast<void>(pta::solve_hip_worklist_adaptive(
          promotion_workload, policy, &timing));
      if (timing.conversions < 3)
        throw std::runtime_error(
            "adaptive promotion did not convert current and delta sets");
    }

    constexpr std::uint32_t base_seed = 0x484950u;
    std::mt19937 rng(base_seed);
    constexpr std::size_t trials = 300;
    for (std::size_t trial = 0; trial < trials; ++trial) {
      const auto seed = static_cast<std::uint32_t>(rng());
      const bool wide = trial >= 250;
      const std::size_t vars = 1 + rng() % (wide ? 16 : 8);
      const std::size_t objects = wide ? 65 + rng() % 66 : rng() % 8;
      const std::size_t constraints = rng() % (wide ? 30 : 12);
      auto generated =
          pta::generator::random_workload(seed, vars, objects, constraints);
      std::istringstream serialized(pta::generator::serialize(generated, seed));
      compare(pta::parse(serialized), "trial " + std::to_string(trial) +
                                          " seed " + std::to_string(seed));
    }
    std::cout << "passed HIP focused and " << trials
              << " seeded differential cases\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

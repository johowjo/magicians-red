#include "pta/solver.hpp"
#include "random_workload.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void compare(const std::vector<pta::Workload> &batch,
             const std::string &label) {
  auto check = [&](const std::vector<pta::Result> &actual,
                   const char *variant) {
    if (actual.size() != batch.size())
      throw std::runtime_error(label + " " + variant +
                               ": batch result count differs");
    for (std::size_t i = 0; i < batch.size(); ++i) {
      const auto expected = pta::solve_reference(batch[i]);
      std::string error;
      if (!pta::verify_fixed_point(batch[i], actual[i], &error))
        throw std::runtime_error(label + " " + variant + " graph " +
                                 std::to_string(i) +
                                 ": fixed-point check failed: " + error);
      if (actual[i].points_to != expected.points_to ||
          actual[i].edges != expected.edges)
        throw std::runtime_error(label + " " + variant + " graph " +
                                 std::to_string(i) +
                                 ": differs from reference");
    }
  };
  check(pta::solve_hip_batch_dense(batch), "native");
  check(pta::solve_hip_batch_active(batch), "active");
}

pta::Workload parse_text(const char *text) {
  std::istringstream input(text);
  return pta::parse(input);
}
} // namespace

int main() {
  try {
    compare({}, "empty batch");
    compare({parse_text("pta-v1\nvars 0\nobjects 0\n"),
             parse_text("pta-v1\nvars 2\nobjects 0\ncopy 0 1\n"),
             parse_text("pta-v1\nvars 5\nobjects 2\nlocation 0 2\n"
                        "location 1 3\naddr 0 0\naddr 2 1\n"
                        "load 0 4\nstore 0 1\n"),
             parse_text("pta-v1\nvars 4\nobjects 2\nlocation 0 2\n"
                        "location 1 3\naddr 0 0\naddr 2 1\n"
                        "copy 2 3\nload 0 3\n")},
            "mixed focused batch");

    std::mt19937 rng(0x42415443u);
    constexpr std::size_t trials = 120;
    for (std::size_t trial = 0; trial < trials; ++trial) {
      std::vector<pta::Workload> batch;
      const auto graphs = 1 + rng() % 6;
      for (std::size_t i = 0; i < graphs; ++i) {
        const auto seed = static_cast<std::uint32_t>(rng());
        const auto vars = 1 + rng() % 10;
        const auto objects = trial % 5 == 0 ? 65 + rng() % 66 : rng() % 10;
        const auto constraints = rng() % 15;
        auto workload =
            pta::generator::random_workload(seed, vars, objects, constraints);
        std::istringstream input(pta::generator::serialize(workload, seed));
        batch.push_back(pta::parse(input));
      }
      compare(batch, "trial " + std::to_string(trial));
    }
    std::cout << "passed HIP batch focused and " << trials
              << " seeded differential cases\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

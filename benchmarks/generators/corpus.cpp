#include "random_workload.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
pta::Workload shaped(const std::string &shape, std::size_t vars,
                     std::uint32_t seed) {
  const auto objects = vars / 2;
  if (shape == "random") {
    auto w = pta::generator::random_workload(seed, vars, objects, vars);
    w.addr.push_back({0, 0});
    return w;
  }

  pta::Workload w;
  w.vars = vars;
  w.objects = objects;
  const auto rotate = [vars, seed](std::size_t node) {
    return (node + seed % vars) % vars;
  };
  for (std::size_t object = 0; object < objects; ++object)
    w.locations.push_back(rotate(objects + object));

  if (shape == "chain") {
    for (std::size_t object = 0; object < 8; ++object)
      w.addr.push_back({rotate(0), object});
    for (std::size_t node = 0; node + 1 < vars; ++node)
      w.copy.push_back({rotate(node), rotate(node + 1)});
  } else if (shape == "hub") {
    for (std::size_t source = 0; source < 8; ++source) {
      w.addr.push_back({rotate(source), source});
      for (std::size_t destination = 8; destination < vars; ++destination)
        w.copy.push_back({rotate(source), rotate(destination)});
    }
  } else if (shape == "indirect") {
    for (std::size_t i = 0; i < 8; ++i) {
      w.addr.push_back({rotate(i), i});
      w.addr.push_back({w.locations[i], 8 + i});
      w.addr.push_back({rotate(32 + i), 16 + i});
      w.load.push_back({rotate(i), rotate(16 + i)});
      w.store.push_back({rotate(i), rotate(32 + i)});
      w.copy.push_back({rotate(16 + i), rotate(48 + i)});
    }
  } else {
    throw std::invalid_argument("unknown workload shape");
  }
  return w;
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: pta_corpus OUTPUT_DIRECTORY\n";
    return 2;
  }
  try {
    std::filesystem::create_directories(argv[1]);
    constexpr std::array<const char *, 4> shapes{"random", "chain", "hub",
                                                 "indirect"};
    constexpr std::array<std::size_t, 3> sizes{64, 128, 256};
    for (const auto *shape : shapes)
      for (const auto vars : sizes)
        for (std::uint32_t replica = 0; replica < 2; ++replica) {
          const auto seed =
              static_cast<std::uint32_t>(vars * 101 + replica * 7919);
          const auto path = std::filesystem::path(argv[1]) /
                            (std::string(shape) + "_" + std::to_string(vars) +
                             "_" + std::to_string(replica) + ".pta");
          std::ofstream output(path);
          if (!output)
            throw std::runtime_error("cannot open " + path.string());
          output << pta::generator::serialize(shaped(shape, vars, seed), seed);
          if (!output)
            throw std::runtime_error("cannot write " + path.string());
          std::cout << path.string() << '\n';
        }
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}

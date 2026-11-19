// pk_build_abstraction --name small --k 169,50,50,50 [--threads N] [--seed S] [--out DIR]
#include <omp.h>

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

#include "abstraction/card_abstraction.h"

namespace {
int usage() {
  std::cerr << "usage: pk_build_abstraction --name NAME --k K0,K1,K2,K3 "
               "[--threads N] [--seed S] [--out DIR]\n";
  return 2;
}
}  // namespace

int main(int argc, char** argv) {
  pk::AbstractionConfig cfg;
  cfg.threads = omp_get_max_threads();
  bool have_k = false;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string flag = argv[i], value = argv[i + 1];
    if (flag == "--name") {
      cfg.name = value;
    } else if (flag == "--k") {
      std::stringstream ss(value);
      std::string part;
      int n = 0;
      while (std::getline(ss, part, ',') && n < 4) cfg.k[n++] = std::stoi(part);
      have_k = n == 4;
    } else if (flag == "--threads") {
      cfg.threads = std::stoi(value);
    } else if (flag == "--seed") {
      cfg.seed = std::stoull(value);
    } else if (flag == "--out") {
      cfg.out_dir = value;
    } else {
      return usage();
    }
  }
  if (cfg.name.empty() || !have_k || argc % 2 == 0) return usage();
  if (cfg.out_dir.empty()) {
    const char* home = std::getenv("HOME");
    cfg.out_dir = std::filesystem::path(home ? home : ".") / ".cache/poker_agent/abstraction" / cfg.name;
  }
  try {
    std::cout << "building '" << cfg.name << "' into " << cfg.out_dir << " with " << cfg.threads
              << " threads\n";
    pk::build_abstraction(cfg, std::cout);
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}

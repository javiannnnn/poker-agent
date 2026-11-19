#include "cfr/checkpoint.h"

#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace pk {
namespace fs = std::filesystem;
namespace {
// v1: float strategy sums. v2: adds the strategy-sum element size (4 or 8 bytes).
constexpr char kMagicV1[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '1'};
constexpr char kMagicV2[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '2'};
using SumT = std::remove_cvref_t<decltype(std::declval<MccfrTrainer&>().strategy_sums()[0])>;

void put_u64(std::ofstream& f, uint64_t v) { f.write(reinterpret_cast<const char*>(&v), 8); }
void put_str(std::ofstream& f, const std::string& s) {
  put_u64(f, s.size());
  f.write(s.data(), static_cast<std::streamsize>(s.size()));
}
template <typename T>
void put_array(std::ofstream& f, const std::vector<T>& v) {
  put_u64(f, v.size());
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
}

struct Reader {
  std::ifstream f;
  std::string path;
  void need(bool ok) const {
    if (!ok) throw std::runtime_error(path + ": truncated or unreadable checkpoint");
  }
  uint64_t u64() {
    uint64_t v = 0;
    f.read(reinterpret_cast<char*>(&v), 8);
    need(static_cast<bool>(f));
    return v;
  }
  std::string str(uint64_t max_len) {
    const uint64_t n = u64();
    need(n <= max_len);
    std::string s(n, '\0');
    f.read(s.data(), static_cast<std::streamsize>(n));
    need(static_cast<bool>(f));
    return s;
  }
  template <typename T>
  void raw(T* out, uint64_t n) {
    f.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(n * sizeof(T)));
    need(static_cast<bool>(f));
  }
};
}  // namespace

void save_checkpoint(const fs::path& file, const MccfrTrainer& trainer, const BettingTree& tree,
                     const std::string& abstraction_meta) {
  const fs::path tmp = file.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    f.write(kMagicV2, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, trainer.iteration());
    put_u64(f, trainer.discounts());
    const auto rngs = trainer.rng_states();
    put_u64(f, rngs.size());
    for (const auto& r : rngs) put_str(f, r);
    put_u64(f, sizeof(SumT));
    put_array(f, trainer.regrets());
    put_array(f, trainer.strategy_sums());
    f.close();
    if (!f) throw std::runtime_error("failed to write " + tmp.string());
  }
  fs::rename(tmp, file);
}

void load_checkpoint(const fs::path& file, MccfrTrainer& trainer, const BettingTree& tree,
                     const std::string& abstraction_meta) {
  Reader r{std::ifstream(file, std::ios::binary), file.string()};
  r.need(static_cast<bool>(r.f));
  char magic[8];
  r.raw(magic, 8);
  const bool v1 = std::memcmp(magic, kMagicV1, 8) == 0;
  if (!v1 && std::memcmp(magic, kMagicV2, 8) != 0) throw std::runtime_error(r.path + ": bad magic");
  if (r.u64() != tree.fingerprint()) throw std::runtime_error(r.path + ": different betting tree");
  if (r.str(1 << 20) != abstraction_meta) throw std::runtime_error(r.path + ": different abstraction");
  const uint64_t iteration = r.u64(), discounts = r.u64();
  const uint64_t n_rng = r.u64();
  r.need(n_rng <= 4096);
  std::vector<std::string> rngs;
  for (uint64_t i = 0; i < n_rng; ++i) {
    rngs.push_back(r.str(1 << 16));
    std::mt19937_64 probe;
    std::istringstream ss(rngs.back());
    ss >> probe;
    if (!ss) throw std::runtime_error(r.path + ": bad rng state");
  }
  const uint64_t sum_size = v1 ? 4 : r.u64();
  if (sum_size != 4 && sum_size != 8) throw std::runtime_error(r.path + ": bad strategy-sum size");

  // Validate every size before touching the trainer, so a failed load changes nothing.
  const uint64_t n = trainer.num_infoset_actions();
  const uint64_t header = static_cast<uint64_t>(r.f.tellg());
  const uint64_t expected = header + 8 + n * 4 + 8 + n * sum_size;
  if (fs::file_size(file) != expected) throw std::runtime_error(r.path + ": truncated or size mismatch");
  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  trainer.regrets().resize(n);
  r.raw(trainer.regrets().data(), n);
  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  auto& sums = trainer.strategy_sums();
  if (sum_size == sizeof(SumT)) {
    r.raw(sums.data(), n);
  } else if (sum_size == 4) {
    std::vector<float> narrow(n);
    r.raw(narrow.data(), n);
    for (uint64_t i = 0; i < n; ++i) sums[i] = static_cast<SumT>(narrow[i]);
  } else {
    throw std::runtime_error(r.path + ": strategy sums wider than this build supports");
  }
  trainer.restore(iteration, discounts, rngs);
}

void save_rotating(const fs::path& dir, const MccfrTrainer& trainer, const BettingTree& tree,
                   const std::string& abstraction_meta) {
  const fs::path ckpt = dir / "checkpoint.bin", prev = dir / "checkpoint.prev.bin",
                 fresh = dir / "checkpoint.new.bin";
  save_checkpoint(fresh, trainer, tree, abstraction_meta);  // complete before rotating
  if (fs::exists(ckpt)) fs::rename(ckpt, prev);
  fs::rename(fresh, ckpt);
}

fs::path load_latest(const fs::path& dir, MccfrTrainer& trainer, const BettingTree& tree,
                     const std::string& abstraction_meta) {
  std::string errors;
  for (const fs::path& p : {dir / "checkpoint.bin", dir / "checkpoint.prev.bin"}) {
    if (!fs::exists(p)) continue;
    try {
      load_checkpoint(p, trainer, tree, abstraction_meta);
      return p;
    } catch (const std::runtime_error& e) {
      errors += std::string(e.what()) + "; ";
    }
  }
  throw std::runtime_error("no loadable checkpoint in " + dir.string() + ": " + errors);
}

}  // namespace pk

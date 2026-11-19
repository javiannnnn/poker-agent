#include "cfr/checkpoint.h"

#include <cstring>
#include <fstream>
#include <stdexcept>

namespace pk {
namespace {
constexpr char kMagic[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '1'};

void put_u64(std::ofstream& f, uint64_t v) { f.write(reinterpret_cast<const char*>(&v), 8); }
void put_str(std::ofstream& f, const std::string& s) {
  put_u64(f, s.size());
  f.write(s.data(), static_cast<std::streamsize>(s.size()));
}
void put_floats(std::ofstream& f, const std::vector<float>& v) {
  put_u64(f, v.size());
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 4));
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
  void floats(std::vector<float>& out) {
    const uint64_t n = u64();
    if (n != out.size()) throw std::runtime_error(path + ": array size mismatch");
    f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(n * 4));
    need(static_cast<bool>(f));
  }
};
}  // namespace

void save_checkpoint(const std::filesystem::path& file, const MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta) {
  const std::filesystem::path tmp = file.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    f.write(kMagic, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, trainer.iteration());
    put_u64(f, trainer.discounts());
    const auto rngs = trainer.rng_states();
    put_u64(f, rngs.size());
    for (const auto& r : rngs) put_str(f, r);
    put_floats(f, trainer.regrets());
    put_floats(f, trainer.strategy_sums());
    if (!f) throw std::runtime_error("failed to write " + tmp.string());
  }
  std::filesystem::rename(tmp, file);
}

void load_checkpoint(const std::filesystem::path& file, MccfrTrainer& trainer,
                     const BettingTree& tree, const std::string& abstraction_meta) {
  Reader r{std::ifstream(file, std::ios::binary), file.string()};
  r.need(static_cast<bool>(r.f));
  char magic[8];
  r.f.read(magic, 8);
  r.need(static_cast<bool>(r.f));
  if (std::memcmp(magic, kMagic, 8) != 0) throw std::runtime_error(r.path + ": bad magic");
  if (r.u64() != tree.fingerprint()) throw std::runtime_error(r.path + ": different betting tree");
  if (r.str(1 << 20) != abstraction_meta) throw std::runtime_error(r.path + ": different abstraction");
  const uint64_t iteration = r.u64(), discounts = r.u64();
  const uint64_t n_rng = r.u64();
  r.need(n_rng <= 4096);
  std::vector<std::string> rngs;
  for (uint64_t i = 0; i < n_rng; ++i) rngs.push_back(r.str(1 << 16));
  // Read into copies so a failed load leaves the trainer untouched.
  std::vector<float> regrets(trainer.regrets().size()), sums(trainer.strategy_sums().size());
  r.floats(regrets);
  r.floats(sums);
  trainer.regrets() = std::move(regrets);
  trainer.strategy_sums() = std::move(sums);
  trainer.restore(iteration, discounts, rngs);
}

}  // namespace pk

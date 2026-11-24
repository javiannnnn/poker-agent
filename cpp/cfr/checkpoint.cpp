#include "cfr/checkpoint.h"

#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace pk {
namespace fs = std::filesystem;
namespace {
// v1: node-major float regrets + float strategy sums.
// v2: node-major float regrets + float/double strategy sums.
// v3: bucket-major split regrets (int64 streets 0..1, int32 streets 2..3) + uint64 strategy sums.
constexpr char kMagicV1[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '1'};
constexpr char kMagicV2[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '2'};
constexpr char kMagicV3[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '3'};

constexpr size_t kIoBufBytes = 4u << 20;  // 4 MB write buffer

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

void validate_rng_state(const std::string& s, const std::string& path) {
  if (s.rfind("x256 ", 0) == 0) {
    const size_t nl = s.find('\n');
    const std::string first = nl == std::string::npos ? s : s.substr(0, nl);
    FastRng probe;
    if (!probe.deserialize(first)) throw std::runtime_error(path + ": bad rng state");
    if (nl != std::string::npos) {
      std::mt19937_64 lprobe;
      std::istringstream ss(s.substr(nl + 1));
      ss >> lprobe;
      if (!ss) throw std::runtime_error(path + ": bad legacy rng state");
    }
  } else {
    std::mt19937_64 probe;
    std::istringstream ss(s);
    ss >> probe;
    if (!ss) throw std::runtime_error(path + ": bad rng state");
  }
}

}  // namespace

void save_checkpoint(const fs::path& file, const MccfrTrainer& trainer, const BettingTree& tree,
                     const std::string& abstraction_meta) {
  const fs::path tmp = file.string() + ".tmp";
  {
    std::vector<char> io_buf(kIoBufBytes);
    std::ofstream f;
    f.rdbuf()->pubsetbuf(io_buf.data(), static_cast<std::streamsize>(io_buf.size()));
    f.open(tmp, std::ios::binary);
    f.write(kMagicV3, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, trainer.iteration());
    put_u64(f, trainer.discounts());
    const auto rngs = trainer.rng_states();
    put_u64(f, rngs.size());
    for (const auto& r : rngs) put_str(f, r);
    put_array(f, trainer.hi_regrets());
    put_array(f, trainer.lo_regrets());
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
  const bool v2 = std::memcmp(magic, kMagicV2, 8) == 0;
  const bool v3 = std::memcmp(magic, kMagicV3, 8) == 0;
  if (!v1 && !v2 && !v3) throw std::runtime_error(r.path + ": bad magic");
  if (r.u64() != tree.fingerprint()) throw std::runtime_error(r.path + ": different betting tree");
  if (r.str(1 << 20) != abstraction_meta) throw std::runtime_error(r.path + ": different abstraction");
  const uint64_t iteration = r.u64(), discounts = r.u64();
  const uint64_t n_rng = r.u64();
  r.need(n_rng <= 4096);
  std::vector<std::string> rngs;
  rngs.reserve(n_rng);
  for (uint64_t i = 0; i < n_rng; ++i) {
    rngs.push_back(r.str(1 << 16));
    validate_rng_state(rngs.back(), r.path);
  }

  const uint64_t n = trainer.num_infoset_actions();
  if (v3) {
    const uint64_t hi_n = trainer.hi_count();
    const uint64_t lo_n = trainer.lo_count();
    const uint64_t header = static_cast<uint64_t>(r.f.tellg());
    const uint64_t expected = header + 8 + hi_n * 8 + 8 + lo_n * 4 + 8 + n * 8;
    if (fs::file_size(file) != expected) throw std::runtime_error(r.path + ": truncated or size mismatch");
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_regrets size mismatch");
    std::vector<int64_t> hi_buf(hi_n);
    r.raw(hi_buf.data(), hi_n);
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    std::vector<int32_t> lo_buf(lo_n);
    r.raw(lo_buf.data(), lo_n);
    if (r.u64() != n) throw std::runtime_error(r.path + ": strategy_sums size mismatch");
    std::vector<uint64_t> sum_buf(n);
    r.raw(sum_buf.data(), n);

    trainer.hi_regrets() = std::move(hi_buf);
    trainer.lo_regrets() = std::move(lo_buf);
    trainer.strategy_sums() = std::move(sum_buf);
    trainer.restore(iteration, discounts, rngs);
    return;
  }

  // v1/v2 backward-compatible load: transpose node-major float/double arrays into bucket-major v3.
  const uint64_t sum_size = v1 ? 4 : r.u64();
  if (sum_size != 4 && sum_size != 8) throw std::runtime_error(r.path + ": bad strategy-sum size");
  const uint64_t header = static_cast<uint64_t>(r.f.tellg());
  const uint64_t expected = header + 8 + n * 4 + 8 + n * sum_size;
  if (fs::file_size(file) != expected) throw std::runtime_error(r.path + ": truncated or size mismatch");

  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  std::vector<float> old_reg(n);
  r.raw(old_reg.data(), n);
  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  std::vector<double> old_sum(n);
  if (sum_size == 8) {
    r.raw(old_sum.data(), n);
  } else {
    std::vector<float> narrow(n);
    r.raw(narrow.data(), n);
    for (uint64_t i = 0; i < n; ++i) old_sum[i] = static_cast<double>(narrow[i]);
  }

  // Transpose node-major [node][bucket][action] -> bucket-major [street][bucket][local_node][action].
  size_t old_pos = 0;
  for (uint32_t nd = 0; nd < tree.num_nodes(); ++nd) {
    const Node& node = tree.node(nd);
    if (node.player == -1) continue;
    const int nb = trainer.num_buckets(node.street);
    const int na = node.num_actions;
    for (int b = 0; b < nb; ++b) {
      const size_t dst = trainer.infoset_index(nd, static_cast<uint16_t>(b));
      for (int a = 0; a < na; ++a) {
        trainer.set_regret_chips(dst + a, static_cast<double>(old_reg[old_pos]));
        trainer.set_strategy_sum(dst + a, old_sum[old_pos]);
        ++old_pos;
      }
    }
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

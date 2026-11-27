#include "cfr/checkpoint.h"

#include <algorithm>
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

template <typename T>
bool put_array_streaming(std::ofstream& f, const std::vector<T>& v, const std::atomic<bool>* cancel) {
  put_u64(f, v.size());
  const char* ptr = reinterpret_cast<const char*>(v.data());
  size_t remaining = v.size() * sizeof(T);
  constexpr size_t kChunkBytes = 4u << 20;
  while (remaining > 0) {
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    const size_t n = std::min(remaining, kChunkBytes);
    f.write(ptr, static_cast<std::streamsize>(n));
    if (!f) return false;
    ptr += n;
    remaining -= n;
  }
  return static_cast<bool>(f);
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

CheckpointSnapshot capture_snapshot(const MccfrTrainer& trainer) {
  CheckpointSnapshot snap;
  snap.iteration = trainer.iteration();
  snap.discounts = trainer.discounts();
  snap.rng_states = trainer.rng_states();
  snap.hi_regrets = trainer.hi_regrets();
  return snap;
}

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

bool save_checkpoint_streaming(const fs::path& file, const CheckpointSnapshot& snap,
                               const MccfrTrainer& trainer, const BettingTree& tree,
                               const std::string& abstraction_meta,
                               const std::atomic<bool>* cancel) {
  const fs::path tmp = file.string() + ".tmp";
  {
    std::vector<char> io_buf(kIoBufBytes);
    std::ofstream f;
    f.rdbuf()->pubsetbuf(io_buf.data(), static_cast<std::streamsize>(io_buf.size()));
    f.open(tmp, std::ios::binary);
    f.write(kMagicV3, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, snap.iteration);
    put_u64(f, snap.discounts);
    put_u64(f, snap.rng_states.size());
    for (const auto& r : snap.rng_states) put_str(f, r);
    put_array(f, snap.hi_regrets);
    if (!put_array_streaming(f, trainer.lo_regrets(), cancel) ||
        !put_array_streaming(f, trainer.strategy_sums(), cancel)) {
      f.close();
      std::error_code ec;
      fs::remove(tmp, ec);
      if (cancel && cancel->load(std::memory_order_relaxed)) return false;
      throw std::runtime_error("failed to write " + tmp.string());
    }
    f.close();
    if (!f) {
      std::error_code ec;
      fs::remove(tmp, ec);
      throw std::runtime_error("failed to write " + tmp.string());
    }
  }
  fs::rename(tmp, file);
  return true;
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
    trainer.hi_regrets().resize(hi_n);
    r.raw(trainer.hi_regrets().data(), hi_n);
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    trainer.lo_regrets().resize(lo_n);
    r.raw(trainer.lo_regrets().data(), lo_n);
    if (r.u64() != n) throw std::runtime_error(r.path + ": strategy_sums size mismatch");
    trainer.strategy_sums().resize(n);
    r.raw(trainer.strategy_sums().data(), n);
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

bool save_rotating_streaming(const fs::path& dir, const CheckpointSnapshot& snap,
                             const MccfrTrainer& trainer, const BettingTree& tree,
                             const std::string& abstraction_meta,
                             const std::atomic<bool>* cancel) {
  const fs::path ckpt = dir / "checkpoint.bin", prev = dir / "checkpoint.prev.bin",
                 fresh = dir / "checkpoint.new.bin";
  if (!save_checkpoint_streaming(fresh, snap, trainer, tree, abstraction_meta, cancel)) return false;
  if (fs::exists(ckpt)) fs::rename(ckpt, prev);
  fs::rename(fresh, ckpt);
  return true;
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

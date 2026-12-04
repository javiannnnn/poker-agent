#include "cfr/checkpoint.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <vector>

#ifdef __linux__
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace pk {
namespace fs = std::filesystem;
namespace {
// v1: node-major float regrets + float strategy sums.
// v2: node-major float regrets + float/double strategy sums.
// v3: bucket-major (mixed player) split regrets (int64 0..1, int32 2..3) + uint64 strategy sums.
// v4: player-split bucket-major [street][player][bucket][node] split regrets + uint64 strategy sums.
constexpr char kMagicV1[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '1'};
constexpr char kMagicV2[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '2'};
constexpr char kMagicV3[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '3'};
constexpr char kMagicV4[8] = {'P', 'K', 'C', 'F', 'R', '0', '0', '4'};

constexpr size_t kIoBufBytes = 4u << 20;  // 4 MB write buffer

void put_u64(std::ofstream& f, uint64_t v) { f.write(reinterpret_cast<const char*>(&v), 8); }
void put_str(std::ofstream& f, const std::string& s) {
  put_u64(f, s.size());
  f.write(s.data(), static_cast<std::streamsize>(s.size()));
}
template <typename T, typename Alloc>
void put_array(std::ofstream& f, const std::vector<T, Alloc>& v) {
  put_u64(f, v.size());
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
}

template <typename T, typename Alloc>
bool put_array_streaming(std::ofstream& f, const std::vector<T, Alloc>& v,
                         const std::atomic<bool>* cancel) {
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

void drop_file_page_cache(const fs::path& p) {
#ifdef __linux__
  const int fd = ::open(p.c_str(), O_RDONLY);
  if (fd >= 0) {
    (void)::fdatasync(fd);
    (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    ::close(fd);
  }
#else
  (void)p;
#endif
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
  snap.hi_sum_shift = trainer.hi_sum_shift();
  snap.lo_sum_shift = trainer.lo_sum_shift();
  snap.rng_states = trainer.rng_states();
  snap.hi_regrets.assign(trainer.hi_regrets().begin(), trainer.hi_regrets().end());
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
    f.write(kMagicV4, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, trainer.iteration());
    put_u64(f, trainer.discounts());
    put_u64(f, (static_cast<uint64_t>(trainer.hi_sum_shift()) << 32) | trainer.lo_sum_shift());
    const auto rngs = trainer.rng_states();
    put_u64(f, rngs.size());
    for (const auto& r : rngs) put_str(f, r);
    put_array(f, trainer.hi_regrets());
    put_array(f, trainer.lo_regrets());
    put_array(f, trainer.hi_sums());
    put_array(f, trainer.lo_sums());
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
    f.write(kMagicV4, 8);
    put_u64(f, tree.fingerprint());
    put_str(f, abstraction_meta);
    put_u64(f, snap.iteration);
    put_u64(f, snap.discounts);
    put_u64(f, (static_cast<uint64_t>(snap.hi_sum_shift) << 32) | snap.lo_sum_shift);
    put_u64(f, snap.rng_states.size());
    for (const auto& r : snap.rng_states) put_str(f, r);
    put_array(f, snap.hi_regrets);
    if (!put_array_streaming(f, trainer.lo_regrets(), cancel) ||
        !put_array_streaming(f, trainer.hi_sums(), cancel) ||
        !put_array_streaming(f, trainer.lo_sums(), cancel)) {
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
  drop_file_page_cache(tmp);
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
  const bool v4 = std::memcmp(magic, kMagicV4, 8) == 0;
  if (!v1 && !v2 && !v3 && !v4) throw std::runtime_error(r.path + ": bad magic");
  if (r.u64() != tree.fingerprint()) throw std::runtime_error(r.path + ": different betting tree");
  if (r.str(1 << 20) != abstraction_meta) throw std::runtime_error(r.path + ": different abstraction");
  const uint64_t iteration = r.u64(), discounts = r.u64();
  const uint64_t shift_word = v4 ? r.u64() : 0u;
  const uint32_t lo_sum_shift = static_cast<uint32_t>(shift_word & 0xFFFFFFFFu);
  const uint32_t hi_sum_shift = static_cast<uint32_t>(shift_word >> 32);
  const uint64_t n_rng = r.u64();
  r.need(n_rng <= 4096);
  std::vector<std::string> rngs;
  rngs.reserve(n_rng);
  for (uint64_t i = 0; i < n_rng; ++i) {
    rngs.push_back(r.str(1 << 16));
    validate_rng_state(rngs.back(), r.path);
  }

  const uint64_t n = trainer.num_infoset_actions();
  if (v4) {
    const uint64_t hi_n = trainer.hi_count();
    const uint64_t lo_n = trainer.lo_count();
    const uint64_t header = static_cast<uint64_t>(r.f.tellg());
    const uint64_t expected = header + 8 + hi_n * 8 + 8 + lo_n * 4 + 8 + hi_n * 8 + 8 + lo_n * 4;
    if (fs::file_size(file) != expected) throw std::runtime_error(r.path + ": truncated or size mismatch");
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_regrets size mismatch");
    trainer.hi_regrets().resize(hi_n);
    r.raw(trainer.hi_regrets().data(), hi_n);
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    trainer.lo_regrets().resize(lo_n);
    r.raw(trainer.lo_regrets().data(), lo_n);
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_sums size mismatch");
    trainer.hi_sums().resize(hi_n);
    r.raw(trainer.hi_sums().data(), hi_n);
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_sums size mismatch");
    trainer.lo_sums().resize(lo_n);
    r.raw(trainer.lo_sums().data(), lo_n);
    trainer.set_hi_sum_shift(hi_sum_shift);
    trainer.set_lo_sum_shift(lo_sum_shift);
    trainer.restore(iteration, discounts, rngs);
    return;
  }

  if (v3) {
    // Transpose v3 mixed-player bucket-major into v4 player-split bucket-major streaming by street.
    const uint64_t hi_n = trainer.hi_count();
    const uint64_t lo_n = trainer.lo_count();
    const uint64_t header = static_cast<uint64_t>(r.f.tellg());
    const uint64_t expected = header + 8 + hi_n * 8 + 8 + lo_n * 4 + 8 + n * 8;
    if (fs::file_size(file) != expected) throw std::runtime_error(r.path + ": truncated or size mismatch");

    struct V3Node {
      uint32_t nd;
      uint32_t old_off;
      uint8_t na;
    };
    std::array<std::vector<V3Node>, 4> v3_nodes;
    std::array<size_t, 4> old_sa{};
    for (uint32_t nd = 0; nd < tree.num_nodes(); ++nd) {
      const Node& node = tree.node(nd);
      if (node.player == -1) continue;
      v3_nodes[node.street].push_back({nd, static_cast<uint32_t>(old_sa[node.street]), node.num_actions});
      old_sa[node.street] += node.num_actions;
    }

    auto read_v3_streets = [&](int s_begin, int s_end, auto& dst_vec, size_t dst_shift) {
      using T = typename std::remove_reference_t<decltype(dst_vec)>::value_type;
      std::vector<T> buf;
      for (int s = s_begin; s < s_end; ++s) {
        const size_t sa = old_sa[s];
        const int nb_tot = trainer.num_buckets(s);
        if (sa == 0 || nb_tot == 0) continue;
        const size_t batch = std::max<size_t>(1, (16u << 20) / (sa * sizeof(T)));
        buf.resize(batch * sa);
        for (int b0 = 0; b0 < nb_tot; b0 += static_cast<int>(batch)) {
          const size_t nb = std::min(batch, static_cast<size_t>(nb_tot - b0));
          r.raw(buf.data(), nb * sa);
          for (size_t bi = 0; bi < nb; ++bi) {
            const T* src = buf.data() + bi * sa;
            const uint16_t b = static_cast<uint16_t>(b0 + bi);
            for (const V3Node& vn : v3_nodes[s]) {
              const size_t dst = trainer.infoset_index(vn.nd, b) - dst_shift;
              std::memcpy(&dst_vec[dst], src + vn.old_off, vn.na * sizeof(T));
            }
          }
        }
      }
    };

    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_regrets size mismatch");
    trainer.hi_regrets().resize(hi_n);
    read_v3_streets(0, 2, trainer.hi_regrets(), 0);
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    trainer.lo_regrets().resize(lo_n);
    read_v3_streets(2, 4, trainer.lo_regrets(), hi_n);
    if (r.u64() != n) throw std::runtime_error(r.path + ": strategy_sums size mismatch");
    trainer.hi_sums().resize(hi_n);
    read_v3_streets(0, 2, trainer.hi_sums(), 0);

    // v3 lo strategy sums are uint64 scaled by kSumScale (65536); convert to uint32 scaled by kLoSumScale (256) >> shift.
    trainer.lo_sums().assign(lo_n, 0);
    const std::streampos lo_sum_pos = r.f.tellg();
    uint64_t max_lo_raw = 0;
    {
      std::vector<uint64_t> buf;
      for (int s = 2; s < 4; ++s) {
        const size_t sa = old_sa[s];
        const int nb_tot = trainer.num_buckets(s);
        if (sa == 0 || nb_tot == 0) continue;
        const size_t batch = std::max<size_t>(1, (16u << 20) / (sa * sizeof(uint64_t)));
        buf.resize(batch * sa);
        for (int b0 = 0; b0 < nb_tot; b0 += static_cast<int>(batch)) {
          const size_t nb = std::min(batch, static_cast<size_t>(nb_tot - b0));
          r.raw(buf.data(), nb * sa);
          for (size_t i = 0; i < nb * sa; ++i)
            if (buf[i] > max_lo_raw) max_lo_raw = buf[i];
        }
      }
    }
    uint32_t shift = 0;
    uint64_t shifted_max = max_lo_raw >> 8;  // 65536 -> 256
    while (shifted_max >= kLoSumRescaleThreshold && shift < 60) {
      shifted_max >>= 1;
      ++shift;
    }
    r.f.seekg(lo_sum_pos);
    r.need(static_cast<bool>(r.f));
    const unsigned total_rshift = 8u + shift;
    {
      std::vector<uint64_t> buf;
      for (int s = 2; s < 4; ++s) {
        const size_t sa = old_sa[s];
        const int nb_tot = trainer.num_buckets(s);
        if (sa == 0 || nb_tot == 0) continue;
        const size_t batch = std::max<size_t>(1, (16u << 20) / (sa * sizeof(uint64_t)));
        buf.resize(batch * sa);
        for (int b0 = 0; b0 < nb_tot; b0 += static_cast<int>(batch)) {
          const size_t nb = std::min(batch, static_cast<size_t>(nb_tot - b0));
          r.raw(buf.data(), nb * sa);
          for (size_t bi = 0; bi < nb; ++bi) {
            const uint64_t* src = buf.data() + bi * sa;
            const uint16_t b = static_cast<uint16_t>(b0 + bi);
            for (const V3Node& vn : v3_nodes[s]) {
              const size_t dst = trainer.infoset_index(vn.nd, b) - hi_n;
              for (int a = 0; a < vn.na; ++a)
                trainer.lo_sums()[dst + a] = static_cast<uint32_t>(src[vn.old_off + a] >> total_rshift);
            }
          }
        }
      }
    }
    trainer.set_hi_sum_shift(0);
    trainer.set_lo_sum_shift(shift);
    trainer.restore(iteration, discounts, rngs);
    return;
  }

  // v1/v2 backward-compatible load: transpose node-major float/double arrays into bucket-major v4.
  trainer.set_hi_sum_shift(0);
  trainer.set_lo_sum_shift(0);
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

void StrategyTable::average_strategy_into(uint32_t node, uint16_t bucket, float* out) const {
  const int na = num_actions_[node];
  const uint8_t s = node_street_[node];
  const uint8_t p = node_player_[node];
  const size_t base =
      street_base_[s][p] + static_cast<size_t>(bucket) * street_actions_[s][p] + local_offset_[node];
  uint32_t sum = 0;
  for (int a = 0; a < na; ++a) sum += probs_[base + a];
  if (sum > 0) {
    const float inv = 1.0f / static_cast<float>(sum);
    for (int a = 0; a < na; ++a) out[a] = static_cast<float>(probs_[base + a]) * inv;
  } else {
    const float u = 1.0f / static_cast<float>(na);
    for (int a = 0; a < na; ++a) out[a] = u;
  }
}

std::vector<float> StrategyTable::average_strategy(uint32_t node, uint16_t bucket) const {
  std::vector<float> out(num_actions_[node]);
  average_strategy_into(node, bucket, out.data());
  return out;
}

namespace {

template <typename T>
void quantize_infoset(const T* src, int na, uint16_t* dst) {
  double total = 0.0;
  for (int a = 0; a < na; ++a) total += static_cast<double>(src[a]);
  if (total > 0.0) {
    const double scale = 65535.0 / total;
    for (int a = 0; a < na; ++a) {
      const uint64_t q = static_cast<uint64_t>(std::llround(static_cast<double>(src[a]) * scale));
      dst[a] = static_cast<uint16_t>(std::min<uint64_t>(q, 65535u));
    }
  } else {
    for (int a = 0; a < na; ++a) dst[a] = 0;
  }
}

void allocate_u16_hugepage(std::vector<uint16_t>& v, size_t n) {
  v.reserve(n);
#ifdef __linux__
  if (n * sizeof(uint16_t) >= (2u << 20)) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(v.data());
    const uintptr_t aligned = addr & ~uintptr_t{4095};
    const size_t len = (addr - aligned) + n * sizeof(uint16_t);
    madvise(reinterpret_cast<void*>(aligned), len, MADV_HUGEPAGE);
  }
#endif
  v.resize(n);
}

}  // namespace

StrategyTable load_strategy_table(const fs::path& file, const BettingTree& tree,
                                  const std::array<int, 4>& num_buckets,
                                  const std::string& abstraction_meta) {
  Reader r{std::ifstream(file, std::ios::binary), file.string()};
  r.need(static_cast<bool>(r.f));
  char magic[8];
  r.raw(magic, 8);
  const bool v1 = std::memcmp(magic, kMagicV1, 8) == 0;
  const bool v2 = std::memcmp(magic, kMagicV2, 8) == 0;
  const bool v3 = std::memcmp(magic, kMagicV3, 8) == 0;
  const bool v4 = std::memcmp(magic, kMagicV4, 8) == 0;
  if (!v1 && !v2 && !v3 && !v4) throw std::runtime_error(r.path + ": bad magic");
  if (r.u64() != tree.fingerprint()) throw std::runtime_error(r.path + ": different betting tree");
  if (r.str(1 << 20) != abstraction_meta) throw std::runtime_error(r.path + ": different abstraction");
  const uint64_t iteration = r.u64();
  (void)r.u64();  // discounts
  if (v4) (void)r.u64();  // lo_sum_shift (cancels out per-infoset normalization)
  const uint64_t n_rng = r.u64();
  r.need(n_rng <= 4096);
  for (uint64_t i = 0; i < n_rng; ++i) validate_rng_state(r.str(1 << 16), r.path);

  StrategyTable tbl;
  tbl.iteration_ = iteration;
  tbl.num_buckets_ = num_buckets;
  const size_t n_nodes = tree.num_nodes();
  tbl.local_offset_.assign(n_nodes, 0);
  tbl.node_street_.assign(n_nodes, 0);
  tbl.node_player_.assign(n_nodes, 0);
  tbl.num_actions_.assign(n_nodes, 0);
  for (auto& sa : tbl.street_actions_) sa.fill(0);
  std::array<std::array<std::vector<uint8_t>, 2>, 4> sp_node_na;
  struct V3MapNode {
    uint32_t old_off;
    uint32_t new_local_off;
    uint8_t player;
    uint8_t na;
  };
  std::array<std::vector<V3MapNode>, 4> v3_map;
  std::array<size_t, 4> old_sa{};
  for (uint32_t nd = 0; nd < n_nodes; ++nd) {
    const Node& node = tree.node(nd);
    if (node.player == -1) continue;
    const uint8_t s = node.street;
    const uint8_t p = static_cast<uint8_t>(node.player);
    tbl.node_street_[nd] = s;
    tbl.node_player_[nd] = p;
    tbl.num_actions_[nd] = node.num_actions;
    const uint32_t new_off = static_cast<uint32_t>(tbl.street_actions_[s][p]);
    tbl.local_offset_[nd] = new_off;
    tbl.street_actions_[s][p] += node.num_actions;
    sp_node_na[s][p].push_back(node.num_actions);
    v3_map[s].push_back({static_cast<uint32_t>(old_sa[s]), new_off, p, node.num_actions});
    old_sa[s] += node.num_actions;
  }
  size_t off = 0;
  for (int s = 0; s < 4; ++s) {
    for (int p = 0; p < 2; ++p) {
      tbl.street_base_[s][p] = off;
      off += static_cast<size_t>(num_buckets[s]) * tbl.street_actions_[s][p];
    }
  }
  const uint64_t hi_n = tbl.street_base_[2][0];
  const uint64_t lo_n = off - hi_n;
  const uint64_t n = off;

  if (v4) {
    const uint64_t header = static_cast<uint64_t>(r.f.tellg());
    const uint64_t expected = header + 8 + hi_n * 8 + 8 + lo_n * 4 + 8 + hi_n * 8 + 8 + lo_n * 4;
    if (fs::file_size(file) != expected)
      throw std::runtime_error(r.path + ": truncated or size mismatch");
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_regrets size mismatch");
    r.f.seekg(static_cast<std::streamoff>(hi_n * sizeof(int64_t)), std::ios::cur);
    r.need(static_cast<bool>(r.f));
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    r.f.seekg(static_cast<std::streamoff>(lo_n * sizeof(int32_t)), std::ios::cur);
    r.need(static_cast<bool>(r.f));

    allocate_u16_hugepage(tbl.probs_, n);
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_sums size mismatch");
    {
      std::vector<uint64_t> buf;
      for (int s = 0; s < 2; ++s) {
        for (int p = 0; p < 2; ++p) {
          const size_t sa = tbl.street_actions_[s][p];
          if (sa == 0 || num_buckets[s] == 0) continue;
          const size_t batch_buckets = std::max<size_t>(1, 2'000'000 / sa);
          buf.resize(batch_buckets * sa);
          for (int b0 = 0; b0 < num_buckets[s]; b0 += static_cast<int>(batch_buckets)) {
            const size_t nb = std::min(batch_buckets, static_cast<size_t>(num_buckets[s] - b0));
            r.raw(buf.data(), nb * sa);
            for (size_t bi = 0; bi < nb; ++bi) {
              const uint64_t* src = buf.data() + bi * sa;
              uint16_t* dst =
                  tbl.probs_.data() + tbl.street_base_[s][p] + (static_cast<size_t>(b0) + bi) * sa;
              size_t pos = 0;
              for (uint8_t na : sp_node_na[s][p]) {
                quantize_infoset(src + pos, na, dst + pos);
                pos += na;
              }
            }
          }
        }
      }
    }
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_sums size mismatch");
    {
      std::vector<uint32_t> buf;
      for (int s = 2; s < 4; ++s) {
        for (int p = 0; p < 2; ++p) {
          const size_t sa = tbl.street_actions_[s][p];
          if (sa == 0 || num_buckets[s] == 0) continue;
          const size_t batch_buckets = std::max<size_t>(1, 4'000'000 / sa);
          buf.resize(batch_buckets * sa);
          for (int b0 = 0; b0 < num_buckets[s]; b0 += static_cast<int>(batch_buckets)) {
            const size_t nb = std::min(batch_buckets, static_cast<size_t>(num_buckets[s] - b0));
            r.raw(buf.data(), nb * sa);
            for (size_t bi = 0; bi < nb; ++bi) {
              const uint32_t* src = buf.data() + bi * sa;
              uint16_t* dst =
                  tbl.probs_.data() + tbl.street_base_[s][p] + (static_cast<size_t>(b0) + bi) * sa;
              size_t pos = 0;
              for (uint8_t na : sp_node_na[s][p]) {
                quantize_infoset(src + pos, na, dst + pos);
                pos += na;
              }
            }
          }
        }
      }
    }
    return tbl;
  }

  if (v3) {
    const uint64_t header = static_cast<uint64_t>(r.f.tellg());
    const uint64_t expected = header + 8 + hi_n * 8 + 8 + lo_n * 4 + 8 + n * 8;
    if (fs::file_size(file) != expected)
      throw std::runtime_error(r.path + ": truncated or size mismatch");
    if (r.u64() != hi_n) throw std::runtime_error(r.path + ": hi_regrets size mismatch");
    r.f.seekg(static_cast<std::streamoff>(hi_n * sizeof(int64_t)), std::ios::cur);
    r.need(static_cast<bool>(r.f));
    if (r.u64() != lo_n) throw std::runtime_error(r.path + ": lo_regrets size mismatch");
    r.f.seekg(static_cast<std::streamoff>(lo_n * sizeof(int32_t)), std::ios::cur);
    r.need(static_cast<bool>(r.f));
    if (r.u64() != n) throw std::runtime_error(r.path + ": strategy_sums size mismatch");

    allocate_u16_hugepage(tbl.probs_, n);
    std::vector<uint64_t> buf;
    for (int s = 0; s < 4; ++s) {
      const size_t sa = old_sa[s];
      if (sa == 0 || num_buckets[s] == 0) continue;
      const size_t batch_buckets = std::max<size_t>(1, 2'000'000 / sa);
      buf.resize(batch_buckets * sa);
      for (int b0 = 0; b0 < num_buckets[s]; b0 += static_cast<int>(batch_buckets)) {
        const size_t nb = std::min(batch_buckets, static_cast<size_t>(num_buckets[s] - b0));
        r.raw(buf.data(), nb * sa);
        for (size_t bi = 0; bi < nb; ++bi) {
          const uint64_t* src = buf.data() + bi * sa;
          const size_t b = static_cast<size_t>(b0) + bi;
          for (const V3MapNode& mn : v3_map[s]) {
            uint16_t* dst = tbl.probs_.data() + tbl.street_base_[s][mn.player] +
                            b * tbl.street_actions_[s][mn.player] + mn.new_local_off;
            quantize_infoset(src + mn.old_off, mn.na, dst);
          }
        }
      }
    }
    return tbl;
  }

  // v1/v2 backward-compatible load: skip regrets and transpose node-major sums directly.
  const uint64_t sum_size = v1 ? 4 : r.u64();
  if (sum_size != 4 && sum_size != 8) throw std::runtime_error(r.path + ": bad strategy-sum size");
  const uint64_t header = static_cast<uint64_t>(r.f.tellg());
  const uint64_t expected = header + 8 + n * 4 + 8 + n * sum_size;
  if (fs::file_size(file) != expected)
    throw std::runtime_error(r.path + ": truncated or size mismatch");
  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  r.f.seekg(static_cast<std::streamoff>(n * 4), std::ios::cur);
  r.need(static_cast<bool>(r.f));
  if (r.u64() != n) throw std::runtime_error(r.path + ": array size mismatch");
  std::vector<double> old_sum(n);
  if (sum_size == 8) {
    r.raw(old_sum.data(), n);
  } else {
    std::vector<float> narrow(n);
    r.raw(narrow.data(), n);
    for (uint64_t i = 0; i < n; ++i) old_sum[i] = static_cast<double>(narrow[i]);
  }
  allocate_u16_hugepage(tbl.probs_, n);
  size_t old_pos = 0;
  for (uint32_t nd = 0; nd < n_nodes; ++nd) {
    const Node& node = tree.node(nd);
    if (node.player == -1) continue;
    const int nb = num_buckets[node.street];
    const int na = node.num_actions;
    const int p = node.player;
    const size_t sbase = tbl.street_base_[node.street][p];
    const size_t sa = tbl.street_actions_[node.street][p];
    const size_t loff = tbl.local_offset_[nd];
    for (int b = 0; b < nb; ++b) {
      const size_t dst = sbase + static_cast<size_t>(b) * sa + loff;
      quantize_infoset(old_sum.data() + old_pos, na, tbl.probs_.data() + dst);
      old_pos += na;
    }
  }
  return tbl;
}

}  // namespace pk

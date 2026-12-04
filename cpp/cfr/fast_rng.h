#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <string>

namespace pk {

// Fast, high-quality PRNG (xoshiro256**, 32-byte register-resident state, cache-line padded).
class alignas(64) FastRng {
 public:
  explicit FastRng(uint64_t seed = 1) { this->seed(seed); }

  void seed(uint64_t x) {
    // SplitMix64 seeding (recommended by Blackman & Vigna).
    for (int i = 0; i < 4; ++i) {
      x += 0x9e3779b97f4a7c15ull;
      uint64_t z = x;
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
      s_[i] = z ^ (z >> 31);
    }
  }

  inline uint64_t next() {
    const uint64_t result = std::rotl(s_[1] * 5, 7) * 9;
    const uint64_t t = s_[1] << 17;
    s_[2] ^= s_[0];
    s_[3] ^= s_[1];
    s_[1] ^= s_[2];
    s_[0] ^= s_[3];
    s_[2] ^= t;
    s_[3] = std::rotl(s_[3], 45);
    return result;
  }

  inline uint64_t operator()() { return next(); }

  // Uniform double in [0, 1).
  inline double uniform_f64() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }

  // Fast division-free ranged uint32 in [0, bound) (Lemire multiply-high).
  inline uint32_t uniform_u32(uint32_t bound) {
    return static_cast<uint32_t>((static_cast<uint64_t>(static_cast<uint32_t>(next())) * bound) >> 32);
  }

  // Fast division-free ranged uint64 in [0, bound) (128-bit Lemire multiply-high).
  inline uint64_t uniform_u64(uint64_t bound) {
#ifdef __SIZEOF_INT128__
    return static_cast<uint64_t>((static_cast<unsigned __int128>(next()) * bound) >> 64);
#else
    const uint64_t r = static_cast<uint64_t>(uniform_f64() * static_cast<double>(bound));
    return r < bound ? r : bound - 1;
#endif
  }

  std::array<uint64_t, 4> state() const { return s_; }
  void set_state(const std::array<uint64_t, 4>& st) { s_ = st; }

  std::string serialize() const {
    std::ostringstream ss;
    ss << "x256 " << s_[0] << ' ' << s_[1] << ' ' << s_[2] << ' ' << s_[3];
    return ss.str();
  }

  bool deserialize(const std::string& text) {
    std::istringstream ss(text);
    std::string tag;
    std::array<uint64_t, 4> st{};
    if (!(ss >> tag >> st[0] >> st[1] >> st[2] >> st[3]) || tag != "x256") return false;
    s_ = st;
    return true;
  }

 private:
  std::array<uint64_t, 4> s_{};
};

}  // namespace pk

#pragma once

#include <cstddef>
#include <cstdlib>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sys/mman.h>
#if !defined(MAP_HUGE_1GB) && defined(MAP_HUGE_SHIFT)
#define MAP_HUGE_1GB (30u << MAP_HUGE_SHIFT)
#endif
#endif

namespace pk {

namespace detail {
#ifdef __linux__
inline std::mutex& huge_map_mu() {
  static std::mutex mu;
  return mu;
}
inline std::vector<std::pair<void*, size_t>>& huge_map_table() {
  static std::vector<std::pair<void*, size_t>> tbl;
  return tbl;
}
inline void record_huge_map(void* p, size_t len) {
  std::lock_guard<std::mutex> lk(huge_map_mu());
  huge_map_table().emplace_back(p, len);
}
inline bool unmap_if_recorded(void* p) noexcept {
  std::lock_guard<std::mutex> lk(huge_map_mu());
  auto& tbl = huge_map_table();
  for (size_t i = 0; i < tbl.size(); ++i) {
    if (tbl[i].first == p) {
      const size_t len = tbl[i].second;
      tbl[i] = tbl.back();
      tbl.pop_back();
      munmap(p, len);
      return true;
    }
  }
  return false;
}
#endif
}  // namespace detail

// Allocator for large CFR tables: on Linux, uses 1 GiB hugetlb pages when available for
// allocations >= 512 MiB (eliminating DTLB misses across 20+ GB working sets on Zen 4),
// otherwise uses 2 MiB-aligned anonymous mmap advised with MADV_HUGEPAGE.
template <typename T>
class HugeAllocator {
 public:
  using value_type = T;

  HugeAllocator() noexcept = default;
  template <typename U>
  constexpr HugeAllocator(const HugeAllocator<U>&) noexcept {}

  T* allocate(size_t n) {
    if (n == 0) return nullptr;
    if (n > size_t(-1) / sizeof(T)) throw std::bad_alloc();
    const size_t bytes = n * sizeof(T);
#ifdef __linux__
    constexpr size_t kOneGiB = size_t{1} << 30;
    constexpr size_t kTwoMiB = size_t{2} << 20;
#ifdef MAP_HUGE_1GB
    if (bytes >= (kOneGiB / 2)) {
      const size_t rounded = (bytes + kOneGiB - 1) & ~(kOneGiB - 1);
      void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB, -1, 0);
      if (p != MAP_FAILED) {
        detail::record_huge_map(p, rounded);
        return static_cast<T*>(p);
      }
    }
#endif
    if (bytes >= kTwoMiB) {
      const size_t rounded = (bytes + kTwoMiB - 1) & ~(kTwoMiB - 1);
      void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (p != MAP_FAILED) {
        madvise(p, rounded, MADV_HUGEPAGE);
        detail::record_huge_map(p, rounded);
        return static_cast<T*>(p);
      }
    }
#endif
    return static_cast<T*>(::operator new(bytes));
  }

  void deallocate(T* p, size_t n) noexcept {
    if (!p || n == 0) return;
#ifdef __linux__
    if (detail::unmap_if_recorded(p)) return;
#endif
    ::operator delete(p);
  }

  template <typename U>
  bool operator==(const HugeAllocator<U>&) const noexcept {
    return true;
  }
  template <typename U>
  bool operator!=(const HugeAllocator<U>&) const noexcept {
    return false;
  }
};

template <typename T>
using HugeVector = std::vector<T, HugeAllocator<T>>;

}  // namespace pk

# Card Abstraction Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Map every (hole cards, board) situation to a bucket per street. Preflop is lossless (169 classes); flop, turn and river use k-means buckets. The result is saved to disk and loaded by the CFR trainer in the next plan.

**Architecture:**
- A new static library `pk_abstraction` builds on `pk_engine`.
- Kevin Waugh's hand-isomorphism indexer (vendored, pinned) gives every suit-isomorphic situation a dense index per street.
- One exact pass over all river indices computes each hand's win probability against a random opponent ("river EHS"). It's stored as a `uint16` table.
- Flop and turn features are histograms of the river EHS over all remaining runouts (distribution-aware), compared with earth mover's distance.
- River features are win probabilities against 8 groups of opponent hands (OCHS), compared with L2 distance.
- k-means is fitted on a sample and then streamed over every index to assign buckets.
- A CLI writes the bucket files. A `CardAbstraction` class loads them.

**Tech Stack:** C++20, OpenMP, CMake, GoogleTest; `kdub0/hand-isomorphism` @ `dabcee4a84c1d62ee6ded9b6ff02ece6823fcc0f` (C, BSD-style license, notice kept).

**Spec:** `docs/PLAN.md` §3.2 (Abstraction), Phase 2

## Global Constraints

- Card encoding is unchanged: `rank * 4 + suit`, with suits `cdhs`. Task 1 verifies that the vendored indexer uses the same encoding.
- Indexer rounds: `{2}`, `{2,3}`, `{2,3,1}`, `{2,3,1,1}`. The sizes must be exactly **169 / 1,286,792 / 13,960,050 / 123,156,254**.
- Streets 0..3 = preflop, flop, turn, river. Bucket ids are `uint16_t`, from 0 to k−1.
- Preflop buckets are the 169 isomorphism indices, lossless.
- Flop and turn histograms have **30 equal-width bins** over river EHS in [0, 1].
- River OCHS uses **8 opponent clusters**: the 169 preflop classes, sorted by preflop equity against a random hand, are cut into 8 consecutive groups of roughly equal combo weight (1326/8 ≈ 166 combos each).
- EHS counts ties as ½, consistent with `equity_vs_random`.
- k-means:
  - k-means++ seeding, then Lloyd iterations.
  - Stop after 100 iterations or when fewer than 0.1% of points change cluster.
  - Fit on at most **2,000,000** sampled points (seeded), then assign every index.
  - Fixed seed gives deterministic output for a fixed thread count.
- Output directory defaults to `$HOME/.cache/poker_agent/abstraction/<name>/`, outside the repo and OneDrive. It holds:
  - `flop.u16`, `turn.u16`, `river.u16` (raw little-endian, one `uint16_t` per index);
  - `river_ehs.u16` (EHS × 65535, rounded);
  - `meta.json` with keys `name, k (array of 4), version: 1, seed, created`.
- Phase 2 first run: `--name small --k 169,50,50,50`.
- Memory: the build must stay under ~3 GB resident, since WSL has 7 GB. Never hold OCHS for all river indices at once.

## Review Focus

1. **Suit isomorphism leaks into bucket ids.** `bucket()` for `AsKs | 2s7h9d` must equal `bucket()` for `AhKh | 2h7s9d`. The suit-permutation test pins this.
2. **Hole and board order.** The indexer treats hole and board as separate rounds, so swapping a hole card with a board card is a *different* situation. Callers must pass hole and board separately, never concatenated in an arbitrary order.
3. **Truncated or mismatched bucket files.** Loading `flop.u16` whose size isn't 1,286,792 × 2 bytes must throw. So must a `meta.json` whose `k` disagrees with the file contents.
4. **Dead cards in features.** Opponent hands and runouts must exclude the hole and board cards. The OCHS weighted-average identity test catches this.
5. **An empty k-means cluster.** During fitting, re-seed an empty cluster from the point farthest from its centroid; never emit a bucket id that has no members in the fitted sample.

---

## File Structure

```
cmake/hand_isomorphism.cmake        FetchContent of kdub0/hand-isomorphism (pinned SHA) as C lib `hand_isomorphism`
cpp/abstraction/indexer.{h,cpp}     HandIndexer: C++ wrapper over the C indexer, per-street index/unindex
cpp/abstraction/features.{h,cpp}    river_ehs, preflop clusters, river_ochs, flop/turn histograms, emd
cpp/abstraction/river_table.{h,cpp} RiverEhsTable: build (parallel), save/load, lookup
cpp/abstraction/kmeans.{h,cpp}      KMeans fit (L2 or EMD), nearest()
cpp/abstraction/card_abstraction.{h,cpp}  build pipeline + CardAbstraction loader
cpp/tools/build_abstraction.cpp     CLI pk_build_abstraction
cpp/tests/{indexer,features,river_table,kmeans,card_abstraction}_test.cpp
THIRD_PARTY_NOTICES.md              Waugh copyright + license text
```

---

### Task 1: Vendored indexer and `HandIndexer`

**Files:**
- Create: `cmake/hand_isomorphism.cmake`, `cpp/abstraction/indexer.h`, `cpp/abstraction/indexer.cpp`, `cpp/tests/indexer_test.cpp`, `THIRD_PARTY_NOTICES.md`
- Modify: `CMakeLists.txt`. Change `project(... LANGUAGES C CXX)`, find OpenMP, add the `pk_abstraction` lib (glob `cpp/abstraction/*.cpp`, links `pk_engine hand_isomorphism OpenMP::OpenMP_CXX`), and link `pk_tests` to `pk_abstraction`.

**Interfaces:**
- Produces, in namespace `pk`:
  - `class HandIndexer` (non-copyable, movable; one indexer covers all 4 streets)
  - `HandIndexer()`
  - `uint64_t size(int street) const`
  - `uint64_t index(int street, const Card hole[2], const Card* board) const` (board holds 0/3/4/5 cards for streets 0..3)
  - `void unindex(int street, uint64_t idx, Card hole[2], Card* board) const`

- [ ] **Step 1:** Write the tests:
  - `size(0..3)` == 169, 1286792, 13960050, 123156254
  - `index(0, AsAh) == index(0, AdAc)` and `!= index(0, AsKs)`
  - suit-permutation invariance: for 10,000 random flop/turn/river situations, applying a random permutation of suits to all cards leaves `index` unchanged
  - round trip: for 10,000 random indices per street, `index(unindex(i)) == i`
  - encoding check: `unindex(0, index(0, AsAh))` yields two aces (rank 12)
- [ ] **Step 2:** Run `ctest --preset wsl -R Indexer`. Expected: FAIL (doesn't compile).
- [ ] **Step 3:** Implement the FetchContent and CMake wiring (compile the C sources `hand_index.c` and `deck.c` as `-std=c11`), the wrapper, and `THIRD_PARTY_NOTICES.md`. If the indexer's card encoding differs from ours, convert inside the wrapper; the tests decide.
- [ ] **Step 4:** Run `ctest --preset wsl -R Indexer`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(abstraction): suit-isomorphic hand indexer`.

### Task 2: Equity features

**Files:**
- Create: `cpp/abstraction/features.h`, `cpp/abstraction/features.cpp`, `cpp/tests/features_test.cpp`

**Interfaces:**
- Consumes: `eval7`, `Card`, `CardMask` (engine); `HandIndexer` (Task 1)
- Produces:
  - `double river_ehs(const Card hole[2], const Card board[5])` (exact, over all 990 opponent hands)
  - `struct PreflopClusters { std::array<uint8_t,169> cluster_of_class; }` and `const PreflopClusters& preflop_clusters()` (computed once, lazily, using `HandIndexer` round 0 and `equity_vs_random` with 100k iters and seed 1)
  - `std::array<float,8> river_ochs(const Card hole[2], const Card board[5], const HandIndexer&)` (entry c = EHS against opponent hands whose preflop class is in cluster c, or 0.5 if no combos remain)
  - `constexpr int kHistBins = 30;` and `using Histogram = std::array<float, kHistBins>;`
  - `using RiverEhsFn = std::function<float(const Card hole[2], const Card board[5])>;`
  - `Histogram turn_histogram(const Card hole[2], const Card board[4], const RiverEhsFn&)` (averages over the 46 rivers)
  - `Histogram flop_histogram(const Card hole[2], const Card board[3], const RiverEhsFn&)` (averages over all 1081 turn+river pairs)
  - `float emd(const float* a, const float* b, int bins)` (the sum of |CDF differences|)

- [ ] **Step 1:** Write the tests:
  - `river_ehs(AsKs, QsJsTs2c3d) == 1.0`
  - for 20 random river situations, `river_ehs` is within 0.005 of `equity_vs_random(…, 200000, seed)`
  - clusters:
    - `AA` is in cluster 7 and `72o` in cluster 0
    - each cluster's combo weight is in [130, 200]
    - the clusters are monotone in preflop equity
  - OCHS identity: for 20 random river situations, the combo-weighted mean of `river_ochs` over clusters (weights = live opponent combos per cluster) equals `river_ehs` within 1e-5
  - histograms:
    - bins sum to 1 (within 1e-5)
    - the turn histogram for the nuts on the turn (`AsKs | QsJsTs2c`) has all its mass in the top bin
    - for 5 random flops, the mean of `flop_histogram` from bin centres is within 0.02 of `equity_vs_random` on the flop (200k iters)
  - `emd({1,0,0},{0,0,1},3) == 2` and `emd(x, x) == 0`
- [ ] **Step 2:** Run `ctest --preset wsl -R Features`. Expected: FAIL.
- [ ] **Step 3:** Implement. In `river_ehs`, evaluate the hero's hand once and loop over the opponent pairs not in the dead-card mask.
- [ ] **Step 4:** Run `ctest --preset wsl -R Features`. Expected: PASS (under 30 s).
- [ ] **Step 5:** Commit: `feat(abstraction): EHS, OCHS and distribution features`.

### Task 3: River EHS table

**Files:**
- Create: `cpp/abstraction/river_table.h`, `cpp/abstraction/river_table.cpp`, `cpp/tests/river_table_test.cpp`

**Interfaces:**
- Consumes: `HandIndexer`, `river_ehs`
- Produces:
  - `class RiverEhsTable`:
    - `static RiverEhsTable build(const HandIndexer&, int threads, uint64_t begin = 0, uint64_t end = UINT64_MAX)` (computes indices `[begin, min(end, size(3)))`; the rest stay 0)
    - `void save(const std::filesystem::path&) const` and `static RiverEhsTable load(const std::filesystem::path&, const HandIndexer&)` (load throws `std::runtime_error` on a size mismatch)
    - `float at(uint64_t river_index) const`
    - `float lookup(const Card hole[2], const Card board[5]) const`
    - `RiverEhsFn as_fn() const`
  - `uint16_t` storage, value = round(ehs × 65535)

- [ ] **Step 1:** Write the tests:
  - `build` over the slice `[0, 20000)` with 4 threads: each `at(i)` equals `river_ehs(unindex(i))` within 1/65535
  - save/load round trip is equal
  - loading a truncated file throws
- [ ] **Step 2:** Run `ctest --preset wsl -R RiverTable`. Expected: FAIL.
- [ ] **Step 3:** Implement with an OpenMP `parallel for schedule(dynamic, 4096)`.
- [ ] **Step 4:** Run `ctest --preset wsl -R RiverTable`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(abstraction): parallel river EHS table`.

### Task 4: k-means

**Files:**
- Create: `cpp/abstraction/kmeans.h`, `cpp/abstraction/kmeans.cpp`, `cpp/tests/kmeans_test.cpp`

**Interfaces:**
- Produces:
  - `enum class Distance { L2, EMD };`
  - `struct KMeansResult { int k, dim; std::vector<float> centroids; std::vector<uint16_t> assignment; int iterations; };`
  - `KMeansResult kmeans_fit(const std::vector<float>& data, int dim, int k, Distance, uint64_t seed, int max_iters = 100)` (requires `2 <= k <= n` and `k <= 65535`, else throws `std::invalid_argument`)
  - `uint16_t nearest(const KMeansResult&, const float* point, Distance)`
  - Centroid update: the coordinate-wise mean (for EMD as well; histograms stay normalised).

- [ ] **Step 1:** Write the tests:
  - three well-separated 2-D blobs (300 points, seeded) with k=3: every blob gets a single, distinct id
  - for EMD on 30-bin one-hot histograms at bins 2, 15 and 28 (with noise), k=3 separates them
  - `k > n` throws
  - the same seed gives identical `assignment`
  - Review Focus 5: data containing duplicates where k-means++ would produce an empty cluster (k=4 with 3 distinct points plus 1 outlier) ends with no empty cluster in `assignment`
  - `nearest` agrees with `assignment` for the fitted points
- [ ] **Step 2:** Run `ctest --preset wsl -R KMeans`. Expected: FAIL.
- [ ] **Step 3:** Implement. Parallelise the assignment step with OpenMP. Re-seed an empty cluster from the farthest point.
- [ ] **Step 4:** Run `ctest --preset wsl -R KMeans`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(abstraction): k-means with L2 and EMD`.

### Task 5: Build pipeline, loader, CLI, full run

**Files:**
- Create: `cpp/abstraction/card_abstraction.h`, `cpp/abstraction/card_abstraction.cpp`, `cpp/tools/build_abstraction.cpp`, `cpp/tests/card_abstraction_test.cpp`, `docs/abstraction.md`
- Modify: `CMakeLists.txt` (add an executable `pk_build_abstraction` linking `pk_abstraction`)

**Interfaces:**
- Consumes: Tasks 1–4
- Produces:
  - `struct AbstractionConfig { std::string name; std::array<int,4> k; uint64_t seed = 1; int threads; std::filesystem::path out_dir; };`
  - `void build_abstraction(const AbstractionConfig&, std::ostream& log)`. Steps:
    1. River EHS table (built, or loaded if `river_ehs.u16` exists).
    2. Flop features for all indices → `kmeans_fit` with EMD (sample ≤ 2M) → assign all → `flop.u16`.
    3. Turn: sample, fit, then streamed assignment → `turn.u16`.
    4. River: sample OCHS, fit L2, then streamed OCHS assignment → `river.u16`.
    5. `meta.json`.
    It logs the elapsed time per step and the smallest and largest bucket size per street.
  - `class CardAbstraction`:
    - `static CardAbstraction load(const std::filesystem::path& dir)` (validates file sizes against `HandIndexer::size` and the max bucket id against `meta.k`; throws `std::runtime_error`)
    - `int num_buckets(int street) const`
    - `uint16_t bucket(int street, const Card hole[2], const Card* board) const` (street 0 returns the preflop index)
  - CLI: `pk_build_abstraction --name small --k 169,50,50,50 [--threads N] [--seed S] [--out DIR]`

- [ ] **Step 1:** Write the tests, using synthetic bucket files written by the test into a temp dir with sizes from `HandIndexer` and a fill of `index % k`:
  - `load` succeeds and `bucket(1, hole, flop) == index(1,…) % k`
  - suit-permuted inputs give the same bucket (Review Focus 1)
  - a truncated `turn.u16` throws
  - `meta.k[2]` smaller than the max id in `turn.u16` throws (Review Focus 3)
  - `num_buckets(0) == 169`
- [ ] **Step 2:** Run `ctest --preset wsl -R CardAbstraction`. Expected: FAIL.
- [ ] **Step 3:** Implement the pipeline, loader and CLI. Use `mmap`-free plain `std::ifstream` reads into `std::vector<uint16_t>` (≈ 300 MB total for the river).
- [ ] **Step 4:** Run `ctest --preset wsl`. Expected: everything passes.
- [ ] **Step 5:** Commit: `feat(abstraction): build pipeline, loader and CLI`.
- [ ] **Step 6 (acceptance run):** Run `pk_build_abstraction --name small --k 169,50,50,50 --threads 14 > logs/abstraction_small.log`.
  - Expected: exits 0 in under 45 min, with peak RSS under 3 GB (check with `/usr/bin/time -v`).
  - Every street's smallest bucket is non-empty.
  - Record the timings, bucket-size range and the mean river EHS per bucket in `docs/abstraction.md`.
- [ ] **Step 7:** Commit: `docs: record small abstraction build`.

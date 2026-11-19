# CFR Blueprint Trainer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:**
- An external-sampling MCCFR trainer for 200bb HUNL over our betting and card abstractions, checked against Kuhn poker's known solution.
- A blueprint bot that plays the trained strategy in the real game, including off-tree bets.
- A local match harness.
- A measured cost estimate for the full GCP run.

**Schedule:** GCP free credits expire around **2027-01-19**.
- This plan must finish by **2026-12-10**.
- The GCP infrastructure plan, written next, by **2026-12-14**.
- The full GCP run must start by **2026-12-20**, leaving four weeks of buffer.

**Architecture:**
- **Betting tree:** built once by simulating the engine's `HandState`, so every tree action is legal by construction.
- **Trainer:** the MCCFR core runs over a `BettingTree` plus a `Dealer` interface. The Kuhn dealer validates the algorithm; the HUNL dealer deals 9 cards and buckets them with `CardAbstraction`.
- **Storage:** one float32 array of regrets and one of strategy sums, indexed by (tree node, bucket of the acting player at that node's street) × action. Updated lock-free with relaxed `std::atomic_ref` (Hogwild-style).
- **Checkpoints:** let a preempted run resume.
- **Blueprint policy:** maps real game states onto the tree, with pseudo-harmonic translation for off-tree bets. Exposed to Python as a bot.

**Tech Stack:** C++20, OpenMP/`std::thread`, CMake, GoogleTest, pybind11, Python 3.12, pytest.

**Spec:** `docs/PLAN.md` §3.3, Phases 2–3; builds on `docs/superpowers/plans/2026-11-19-card-abstraction.md`.

## Global Constraints

- **Game:** 50/100 blinds, 20000 stacks (`GameConfig{}`).
- **Engine rules are authoritative:** the tree builder and the policy only produce actions `HandState::apply` accepts.
- **Bet sizes are pot fractions:** `raise_to = street_max + f × (pot + call_amount)`, using the *current real* pot.
  - The result is clamped to `[min_to, max_to]`.
  - If it comes to ≥ 0.85 × `max_to`, it becomes all-in (`max_to`).
  - Duplicate sizes after clamping are dropped.
  - All-in is always offered when betting is legal.
- **Betting abstraction presets.** Each lists first-bet fractions, raise fractions and the raise cap per street:
  - `tiny`: every street first {1.0}, raise {1.0}, cap 2.
  - `small`: preflop first {0.5, 1.0}, raise {1.0}, cap 3. Postflop first {0.33, 0.75, 1.25}, raise {1.0}, cap 2.
  - (`full` is set after the Phase 2 measurement, in the GCP plan.)
- **Info set** = (tree node id, bucket of the acting player at the node's street). Imperfect recall: earlier streets' buckets aren't part of the key.
- **MCCFR:**
  - External sampling, with the traverser alternating per iteration.
  - At traverser nodes, explore all actions and add regrets.
  - At opponent nodes, sample one action from the current strategy and add the current strategy σ (weight 1) to the strategy sum.
  - Regret matching uses positive regrets; uniform if none are positive.
- **Linear discounting:** after every `discount_every` iterations (default 1,000,000), while iteration ≤ `discount_until` (default 50,000,000), multiply all regrets and strategy sums by `T/(T+1)`, where T is the number of discounts so far, starting at 1.
- **Utilities** are in chips from the traverser's point of view.
  - Fold: −own contribution if the traverser folded, else +the opponent's contribution.
  - Showdown: +opp / −own / 0 for win / loss / tie.
- **Determinism:** with `threads = 1` and a fixed seed, training is bit-for-bit reproducible.
- **Off-tree translation** (pseudo-harmonic, Ganzfried & Sandholm 2013):
  - For a real bet fraction x between neighbouring tree fractions A < x < B, map to A with probability `((B − x)(1 + A)) / ((B − A)(1 + x))`, else to B.
  - Below the smallest tree fraction, map to it; above the largest, map to the largest.
  - All-in maps to the all-in child.
- **Checkpoints:**
  - The header holds magic `PKCFR001`, a tree fingerprint (FNV-1a over node structure), the abstraction's `meta.json` text, the iteration count, the discount count and each thread's RNG state.
  - Followed by the regret and strategy-sum arrays.
  - Loading with a different tree or abstraction throws.
  - Writes go to `*.tmp` and are then renamed.
- **Outputs** go to `$HOME/.cache/poker_agent/blueprints/<name>/`, outside the repo.

## Review Focus

1. **The opponent bets a size not in the tree** (e.g. 0.6 pot when the tree has 0.33 and 0.75). The policy must translate it and keep tracking a valid tree node. Our next action must be legal in the *real* state, sized against the real pot.
2. **The real state hits the stack before the tree does.** After translation the tree may think chips remain while the real stacks are all-in, or the other way round. The policy must never send an illegal action; if no tree action is legal, it falls back to check or call.
3. **A resumed checkpoint continues the run instead of restarting it.** The iteration and discount counts are restored, and a checkpoint from a different abstraction or betting preset is refused.
4. **Hogwild updates produce NaN or infinite regrets** after long runs. Regret matching must treat non-finite values as 0, and the trainer reports a count of non-finite entries at each checkpoint.
5. **Match variance hides a broken bot.** The harness plays mirrored deals: each deal twice with seats swapped. A bot against itself must come out at exactly 0.

---

## File Structure

```
cpp/cfr/betting.{h,cpp}        BettingAbstraction presets, BettingTree, Node, tree builder, fingerprint
cpp/cfr/dealer.{h,cpp}         Dealer interface, Deal, HunlDealer (cards → buckets, showdown sign)
cpp/cfr/mccfr.{h,cpp}          InfoSetTable (layout, regret matching), MccfrTrainer (iterate, discount, threads)
cpp/cfr/checkpoint.{h,cpp}     save/load with fingerprint checks
cpp/cfr/policy.{h,cpp}         BlueprintPolicy: real state → tree node (translation), action probabilities
cpp/tools/train.cpp            CLI pk_train
cpp/tests/{betting,mccfr_kuhn,hunl_dealer,checkpoint,policy}_test.cpp
cpp/bindings/pk_module.cpp     (modify) expose BlueprintPolicy
python/poker_agent/bots.py     (modify) BlueprintBot, registered as "blueprint"
python/poker_agent/match.py    local mirrored-deal match harness
python/tests/{test_match,test_blueprint_bot}.py
docs/blueprint_small.md        Phase 2 results + GCP cost extrapolation
```

`CMakeLists.txt` gains a `pk_cfr` library (glob `cpp/cfr/*.cpp`, linking `pk_abstraction`) and a `pk_train` executable. `pk_tests` and `_pk` link `pk_cfr`.

---

### Task 1: Betting abstraction and tree

**Files:** Create `cpp/cfr/betting.{h,cpp}` and `cpp/tests/betting_test.cpp`. Modify `CMakeLists.txt` (the `pk_cfr` lib).

**Interfaces:**
- Consumes: `HandState`, `Action`, `LegalActions`, `GameConfig` (engine)
- Produces:
  - `struct BettingAbstraction { std::string name; std::array<std::vector<double>,4> first_bet, raise; std::array<int,4> max_raises; static BettingAbstraction preset(std::string_view); };` (throws `std::invalid_argument` for an unknown name)
  - `std::vector<Action> abstract_actions(const HandState&, const BettingAbstraction&, int raises_this_street)` (the legal abstract actions in a fixed order: fold, check/call, bets in increasing size, all-in last)
  - `struct Node { int8_t player; uint8_t street; bool fold_terminal; int8_t folder; int32_t contrib[2]; uint32_t first_child; uint8_t num_actions; uint32_t infoset_offset; };` (`player = -1` for terminals)
  - `class BettingTree`:
    - `static BettingTree build(const BettingAbstraction&, GameConfig = {})`
    - `static BettingTree from_nodes(std::vector<Node>, std::vector<Action>)` (for hand-built test games)
    - `const Node& node(uint32_t) const`, `uint32_t root() const`, `size_t num_nodes() const`
    - `const Action& action(uint32_t node, int i) const`, `uint32_t child(uint32_t node, int i) const`
    - `uint64_t fingerprint() const`
    - `std::string action_string(uint32_t node) const` (the Slumbot-format path from the root, for debugging and tests)

- [ ] **Step 1:** Write the tests:
  - `preset("nope")` throws.
  - `tiny` tree: the root player is the SB (seat 1). The root's actions are exactly `{f, c, b300, b20000}`: 1.0 pot = 100 + 1.0 × (150 + 50) = 300.
  - Every non-terminal node of the `tiny` and `small` trees: its `action_string`, re-parsed by `parse_action_string`, is non-terminal. Applying each child action is legal, and the child's terminal flags match the engine.
  - Every terminal's `contrib` equals the engine's `committed()` for that path.
  - The ≥ 0.85 × `max_to` rule: in a state where 1.25 pot comes to 0.9 × `max_to`, `abstract_actions` contains `max_to` and not the 1.25 size.
  - The raise cap: no `small` path has more than 3 bets preflop or more than 2 bets on any postflop street.
  - The fingerprint is stable across two builds and differs between `tiny` and `small`.
  - Print the node counts with `RecordProperty`.
- [ ] **Step 2:** Run `ctest --preset wsl -R Betting`. Expected: FAIL (doesn't compile).
- [ ] **Step 3:** Implement it. Build depth-first by copying `HandState`. Assign `infoset_offset` later, in Task 2.
- [ ] **Step 4:** Run `ctest --preset wsl -R Betting`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(cfr): betting abstraction and engine-checked betting tree`.

### Task 2: MCCFR core, validated on Kuhn poker

**Files:** Create `cpp/cfr/dealer.{h,cpp}`, `cpp/cfr/mccfr.{h,cpp}` and `cpp/tests/mccfr_kuhn_test.cpp`.

**Interfaces:**
- Consumes: `BettingTree`, `Node` (Task 1)
- Produces:
  - `struct Deal { std::array<std::array<uint16_t,4>,2> bucket; int8_t showdown; };` (`showdown`: +1 seat 0 wins, −1 seat 1 wins, 0 tie)
  - `class Dealer { public: virtual ~Dealer() = default; virtual int num_buckets(int street) const = 0; virtual Deal deal(std::mt19937_64&) const = 0; };`
  - `struct MccfrConfig { uint64_t seed = 1; int threads = 1; uint64_t discount_every = 1'000'000; uint64_t discount_until = 50'000'000; };`
  - `class MccfrTrainer`:
    - `MccfrTrainer(const BettingTree&, const Dealer&, MccfrConfig)` (assigns infoset offsets and allocates the arrays)
    - `void run(uint64_t iterations)`
    - `uint64_t iteration() const`
    - `size_t num_infoset_actions() const`
    - `size_t memory_bytes() const`
    - `std::vector<float> average_strategy(uint32_t node, uint16_t bucket) const`
    - `std::vector<float> current_strategy(uint32_t node, uint16_t bucket) const`
    - `size_t count_nonfinite() const`
    - accessors used by Task 4: `std::vector<float>& regrets()`, `std::vector<float>& strategy_sums()`, `uint64_t discounts() const`, `void restore_counters(uint64_t iteration, uint64_t discounts)`
  - Test helper only (in the test file): `build_kuhn_tree()`, `KuhnDealer`, and `kuhn_exploitability(trainer)`, which is an exact best response over the 6 deals.

- [ ] **Step 1:** Write the tests:
  - Kuhn: antes 1, one bet size of 1, a 3-card deck, bucket = card, player 0 acts first. After 200,000 iterations (threads 1, seed 1, `discount_every` 1,000, `discount_until` 100,000):
    - exploitability < 0.01
    - player 0's expected value under the average strategies is −1/18 ± 0.01
  - Regret matching with all non-positive regrets gives uniform; with NaN regret entries it treats them as 0 (Review Focus 4).
  - Two runs with threads 1 and the same seed give identical `average_strategy` everywhere.
  - Threads 4 for 200,000 iterations still gives exploitability < 0.02.
- [ ] **Step 2:** Run `ctest --preset wsl -R MccfrKuhn`. Expected: FAIL.
- [ ] **Step 3:** Implement it, following the Global Constraints. Threads run independent iteration loops over shared arrays, updating through `std::atomic_ref<float>::fetch_add(…, relaxed)`. Discounting runs at iteration boundaries behind a barrier.
- [ ] **Step 4:** Run `ctest --preset wsl -R MccfrKuhn`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(cfr): external-sampling MCCFR validated on Kuhn poker`.

### Task 3: HUNL dealer

**Files:** Create `cpp/tests/hunl_dealer_test.cpp`. Modify `cpp/cfr/dealer.{h,cpp}`.

**Interfaces:**
- Consumes: `Dealer`, `Deal` (Task 2); `CardAbstraction` and `eval7` (earlier plans)
- Produces:
  - `using BucketFn = std::function<uint16_t(int street, const Card hole[2], const Card* board)>;`
  - `class HunlDealer : public Dealer`:
    - `HunlDealer(BucketFn, std::array<int,4> num_buckets)`
    - `static HunlDealer from_abstraction(const CardAbstraction&)` (the abstraction must outlive the dealer)
  - `deal()` draws 9 distinct cards: seat-0 hole, seat-1 hole, 5 board cards. It fills `bucket[p][s]` using board prefixes of 0/3/4/5 cards, and `showdown` from `eval7`.

- [ ] **Step 1:** Write the tests, with a fake `BucketFn` (preflop = the class from `HandIndexer`, later streets = 0, `num_buckets {169,1,1,1}`):
  - 100,000 deals: the 9 cards are always distinct (exposed for tests via `deal_cards(rng, Card out[9])`).
  - `showdown` matches a direct `eval7` comparison.
  - Showdown frequencies over 100k deals: ties ≈ 4.5%, wins symmetric between seats within 1%.
  - Training `tiny` with this dealer for 20,000 iterations on 2 threads: no non-finite entries, `iteration() == 20000`.
  - The SB's average root strategy folds `72o` more often than `AA`.
- [ ] **Step 2:** Run `ctest --preset wsl -R HunlDealer`. Expected: FAIL.
- [ ] **Step 3:** Implement it.
- [ ] **Step 4:** Run `ctest --preset wsl -R HunlDealer`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(cfr): HUNL dealer over card abstraction`.

### Task 4: Checkpoints and trainer CLI

**Files:** Create `cpp/cfr/checkpoint.{h,cpp}`, `cpp/tools/train.cpp` and `cpp/tests/checkpoint_test.cpp`. Modify `CMakeLists.txt` (the `pk_train` exe).

**Interfaces:**
- Consumes: `MccfrTrainer`, `BettingTree::fingerprint`, the abstraction directory
- Produces:
  - `void save_checkpoint(const std::filesystem::path& file, const MccfrTrainer&, const BettingTree&, const std::string& abstraction_meta)`
  - `void load_checkpoint(const std::filesystem::path& file, MccfrTrainer&, const BettingTree&, const std::string& abstraction_meta)` (throws `std::runtime_error` on a magic, fingerprint, meta or size mismatch)
  - CLI: `pk_train --name NAME --abstraction DIR --betting PRESET [--threads N] [--seed S] (--iterations N | --minutes M) [--checkpoint-minutes 30] [--out DIR] [--resume]`
    - It prints iterations/s, `memory_bytes`, the non-finite count and elapsed time every checkpoint.
    - It writes `checkpoint.bin` (plus `checkpoint.prev.bin`, the previous one kept).
    - `--resume` loads `checkpoint.bin` and continues.

- [ ] **Step 1:** Write the tests, using the Kuhn tree and dealer from a shared test header `cpp/tests/kuhn.h` (moved out of the Task 2 test):
  - Resume (Review Focus 3):
    - Train 1,000 iterations, save, load into a fresh trainer and continue 1,000 more; train 2,000 iterations straight in another run (threads 1, same seed).
    - After the reload, `iteration()` is 1,000 and `discounts()` is restored.
    - The final `average_strategy` is bit-identical to the straight run, so the checkpoint also stores each thread's RNG state.
  - Loading with a different tree fingerprint throws.
  - Loading with different meta text throws.
  - A truncated file throws.
  - No `.tmp` file is left behind.
- [ ] **Step 2:** Run `ctest --preset wsl -R Checkpoint`. Expected: FAIL.
- [ ] **Step 3:** Implement the checkpoint code and the CLI.
- [ ] **Step 4:** Run `ctest --preset wsl -R Checkpoint`. Expected: PASS. Then smoke-test it: `pk_train --name smoke --abstraction ~/.cache/poker_agent/abstraction/small --betting tiny --threads 4 --minutes 2`, then the same with `--resume --minutes 1`.
  - Expected: both exit 0.
  - The second run starts at the first run's iteration count.
  - Iterations/s is printed.
- [ ] **Step 5:** Commit: `feat(cfr): checkpoints and pk_train CLI`.

### Task 5: Blueprint policy, translation and Python bot

**Files:** Create `cpp/cfr/policy.{h,cpp}`, `cpp/tests/policy_test.cpp` and `python/tests/test_blueprint_bot.py`. Modify `cpp/bindings/pk_module.cpp` and `python/poker_agent/bots.py`.

**Interfaces:**
- Consumes: `BettingTree`, `MccfrTrainer`/checkpoint, `CardAbstraction`, `HandState`
- Produces:
  - `class BlueprintPolicy`:
    - `static BlueprintPolicy load(const std::filesystem::path& blueprint_dir, const std::filesystem::path& abstraction_dir, const BettingAbstraction&)` (`blueprint_dir` contains `checkpoint.bin`)
    - `std::vector<std::pair<Action,float>> action_probs(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const`
    - `Action act(const HandState& real, const Card hole[2], const Card* board, std::mt19937_64& rng) const`
    - `uint32_t locate(const HandState& real, std::mt19937_64& rng) const` (replays the real history onto the tree with translation)
  - Our actions map to real actions by re-applying the tree action's pot fraction to the real state (the same formula as `abstract_actions`), then clamping to legal.
  - If the located node is terminal or has no legal mapped action: check if possible, else call (Review Focus 2).
  - `double translate_low_prob(double A, double B, double x)` (the pseudo-harmonic probability of mapping to A)
  - Python:
    - `_pk.BlueprintPolicy(blueprint_dir: str, abstraction_dir: str, betting: str)` with `.act(state, hole, board, seed) -> str` and `.action_probs(state, hole, board, seed) -> dict[str, float]`
    - `bots.BlueprintBot(blueprint_dir, abstraction_dir, betting="small", seed=0)` with `name = "blueprint"`
    - `BOTS` gains `"blueprint"`, built from the env vars `PK_BLUEPRINT_DIR`, `PK_ABSTRACTION_DIR` and `PK_BETTING` (default `small`)

- [ ] **Step 1:** Write the tests:
  - `translate_low_prob(A,B,A) == 1`, `(A,B,B) == 0`; for x = 0.5 with A = 0.33, B = 0.75, the result matches the formula; monotone decreasing in x.
  - Using a `tiny` blueprint trained in-test for 5,000 iterations with a fake 1-bucket abstraction written to a temp dir:
    - For 2,000 random real histories made of random legal real actions (any sizes), `locate` returns a non-terminal node whenever the real state isn't terminal, and `act` returns an action `HandState::apply` accepts (Review Focus 1 and 2).
    - `action_probs` sum to 1 ± 1e-5.
  - Python: `BlueprintBot.act` on 500 random states returns legal tokens (reusing `random_states` from `test_bots.py`, moved to `python/tests/helpers.py`).
- [ ] **Step 2:** Run `ctest --preset wsl -R Policy && pytest python/tests/test_blueprint_bot.py`. Expected: FAIL.
- [ ] **Step 3:** Implement it. In the C++ test, the fake abstraction is a directory with `meta.json` `k = [169,2,2,2]` and bucket files filled with `index % 2`, as in `card_abstraction_test.cpp`; factor that writer into `cpp/tests/fake_abstraction.h`.
- [ ] **Step 4:** Rebuild and run both commands. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(cfr): blueprint policy with pseudo-harmonic translation`.

### Task 6: Local mirrored-deal match harness

**Files:** Create `python/poker_agent/match.py` and `python/tests/test_match.py`.

**Interfaces:**
- Consumes: `Bot`, `Observation` (`bots.py`); `_pk.HandState`, `_pk.eval7`
- Produces:
  - `@dataclass class MatchResult: deals: int; a_chips: int; bb_per_100: float; ci95: float`
  - `def play_mirrored(a: Bot, b: Bot, deals: int, seed: int) -> MatchResult`. Each deal is dealt once and played twice with seats swapped; chips are from A's point of view. `ci95 = 1.96 × stdev(per-deal-pair bb) / sqrt(deals) × 100`.
  - CLI: `python -m poker_agent.match --a blueprint --b equity --deals 10000 --seed 1`

- [ ] **Step 1:** Write the tests:
  - `CheckCallBot` against `CheckCallBot` gives exactly 0 chips (Review Focus 5).
  - `EquityBot` against `CheckCallBot` over 2,000 deals: A's bb/100 > 0.
  - A scripted bot that always folds loses exactly 50 chips per hand as SB and wins nothing as BB against `CheckCallBot`.
  - The result is deterministic for a fixed seed.
- [ ] **Step 2:** Run `pytest python/tests/test_match.py`. Expected: FAIL.
- [ ] **Step 3:** Implement it. Hand flow reuses the engine: deal 9 cards, ask the bot whose seat is to act, and score with `net_chips` at the end.
- [ ] **Step 4:** Run `pytest python/tests/test_match.py`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat: mirrored-deal local match harness`.

### Task 7: Phase 2 acceptance and GCP cost extrapolation

**Files:** Create `docs/blueprint_small.md`.

- [ ] **Step 1:** Train: `pk_train --name small-v1 --abstraction ~/.cache/poker_agent/abstraction/small --betting small --threads 14 --minutes 120 --checkpoint-minutes 15`. Keep a copy of the 30-minute checkpoint as `checkpoint.30min.bin`.
  - Expected: exits 0, with a non-finite count of 0 at every checkpoint.
- [ ] **Step 2:** Matches, 10,000 mirrored deals each, against the final blueprint:
  - `checkcall`, `potbet` and `equity`: each must show bb/100 > 0 with the CI excluding 0.
  - The 30-minute checkpoint, loaded as a second `BlueprintBot`: the final blueprint must have bb/100 ≥ 0.
- [ ] **Step 3:** Measure and record:
  - iterations/s on 14 threads;
  - `memory_bytes`;
  - node count and infoset-action count;
  - the match table.
- [ ] **Step 4:** Extrapolate in `docs/blueprint_small.md`:
  - Memory = infoset-actions × 8 bytes for candidate full configurations (e.g. 200 buckets per postflop street, plus a richer preset). Throughput scaled to 56 or 96 vCPUs.
  - Iterations reachable for ~100 USD at the spot prices of the target machines. **Read the prices from the console or the pricing page; don't guess.**
  - Recommend one full configuration and machine. That choice is the GCP plan's input.
- [ ] **Step 5 (gate):**
  - If the blueprint doesn't beat all three baselines, stop and diagnose with superpowers:systematic-debugging before any GCP spend.
  - Otherwise commit: `docs: small blueprint results and GCP cost extrapolation`.

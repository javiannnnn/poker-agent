# Foundation: Engine and Slumbot Client Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A tested C++ poker engine (cards, 7-card evaluator, HUNL state and Slumbot action strings) exposed to Python, plus a polite Slumbot API client, baseline bots and a session runner. Gate: play 1,000 hands against Slumbot with no errors.

**Architecture:** The rules live in exactly one place, a C++20 static library `pk_engine`. A pybind11 module `_pk` exposes it to Python. The Python package `poker_agent` holds the HTTP client, the bot protocol, the baselines, the hand logger and the CLI runner. Later phases (abstraction, CFR, search) link against `pk_engine`.

**Tech Stack:** C++20, CMake ≥ 3.24 + Ninja, GoogleTest and pybind11 (via FetchContent), g++ 15 in WSL2 Ubuntu, Python 3.12+, `requests`, `pytest`.

**Spec:** `docs/PLAN.md` (Phase 0 and Phase 1)

## Global Constraints

- Game: heads-up no-limit hold'em, small blind 50, big blind 100, stack 20000, stacks reset every hand.
- Build and test inside WSL2 Ubuntu. Put the build tree and venv in the WSL home directory (`~/.cache/poker_agent/build`, `~/.venvs/poker_agent`), not under OneDrive.
- Card index = `rank * 4 + suit`. Rank 0..12 = `2..A` (chars `23456789TJQKA`). Suit 0..3 = chars `cdhs`. Text form is `"As"`, `"Td"`.
- Engine seats: `Seat::BigBlind = 0`, `Seat::SmallBlind = 1`. The small blind acts first preflop; the big blind acts first on every later street.
- Action-string tokens: `k` (check), `c` (call), `f` (fold), `b<N>` (bet/raise *to* N = the actor's total chips on the current street, blinds included). Streets are separated by `/`.
- Min raise: `min_to = street_max + max(last_increment_this_street, 100)`. `last_increment` resets each street (it starts at 100 preflop, from the big blind). `max_to = 20000 - chips committed on earlier streets`. If `min_to > max_to`, the only legal bet is `max_to`, i.e. all-in.
- Slumbot API, `https://slumbot.com`:
  - `POST /api/new_hand {token?}` and `POST /api/act {token, incr}`.
  - Always adopt the newest `token` from any response.
  - Response fields: `action`, `client_pos`, `hole_cards`, `board`, `winnings`, `error_msg`, plus possibly `bot_hole_cards`. **Log the raw response** so unknown fields are captured.
- Politeness, as approved by the maintainer in slumbot2019 issue #49:
  - One sequential session only, with ≥ 500 ms between requests.
  - Exponential backoff on HTTP 429/5xx and timeouts: 1, 2, 4, … up to 60 s, at most 6 tries.
  - Request timeout 30 s.
- Optional login comes only from env vars `SLUMBOT_USER` / `SLUMBOT_PASS`. Never write credentials to disk or logs.

## Review Focus

1. **The hand ends inside the `new_hand` response.** We are the big blind and Slumbot folds its small blind preflop. The runner must log the result and not call `act`.
2. **All-in followed by a runout.** For example `b20000c` with no later-street tokens (or with empty `///`). This must parse as terminal, with all five board cards dealt.
3. **A raise blocked by the stack.** When `min_to > max_to`, `legal()` offers only the all-in `max_to`, and `b<max_to>` is accepted.
4. **A retried `act` that the server already applied.** After the retry the server returns `error_msg`. The runner logs it, abandons the hand and starts a new one. It never loops on the same action.
5. **An `error_msg` on any response** (expired token, illegal action). Surface it as `SlumbotError`. The session continues; it does not crash.

---

## File Structure

```
CMakeLists.txt                 top-level: options, FetchContent, subdirs
CMakePresets.json              "wsl" preset (Ninja, Release+asserts, binaryDir in ~/.cache)
scripts/setup_wsl.sh           apt deps + venv + pip install
pyproject.toml                 python package metadata, pytest config
cpp/engine/cards.{h,cpp}       Card type, parse/format, Deck
cpp/engine/eval.{h,cpp}        eval5 / eval7, HandRank, category()
cpp/engine/game.{h,cpp}        GameConfig, Seat, Action, LegalActions, HandState
cpp/engine/equity.{h,cpp}      Monte Carlo equity vs a random hand
cpp/tests/*_test.cpp           GoogleTest per engine file
cpp/bindings/pk_module.cpp     pybind11 module _pk
python/poker_agent/__init__.py
python/poker_agent/slumbot_client.py   HTTP client, rate limit, backoff
python/poker_agent/bots.py             Bot protocol + baseline bots
python/poker_agent/hand_log.py         JSONL hand logger
python/poker_agent/play.py             CLI session runner
python/tests/*.py              pytest
tests/fixtures/slumbot_hands.jsonl     captured real hands (Task 8)
docs/slumbot_api.md            observed API behaviour (Task 8)
```

---

### Task 1: Scaffold, build system, toolchain

**Files:**
- Create: `CMakeLists.txt`, `CMakePresets.json`, `scripts/setup_wsl.sh`, `pyproject.toml`, `.gitignore`, `cpp/tests/smoke_test.cpp`, `python/poker_agent/__init__.py`, `python/tests/test_smoke.py`

**Interfaces:**
- Produces:
  - CMake targets `pk_engine` (static lib), `pk_tests` (gtest executable), `_pk` (pybind11 module whose output dir is `python/poker_agent/`).
  - Commands: `cmake --preset wsl`, `cmake --build --preset wsl`, `ctest --preset wsl`, and `pytest` run from the repo root.

- [ ] **Step 1:** Write `scripts/setup_wsl.sh`. It runs `apt-get install -y cmake ninja-build python3-dev python3-venv`, creates `~/.venvs/poker_agent`, and runs `pip install -e '.[dev]'`. The dev extras are `pytest` and `requests`.
- [ ] **Step 2:** Run `wsl -d Ubuntu -- bash scripts/setup_wsl.sh`. Expected: it exits 0, and `cmake --version` reports ≥ 3.24.
- [ ] **Step 3:** Write `CMakeLists.txt`:
  - C++20, `-O2 -g -Wall -Wextra`, assertions on.
  - FetchContent `googletest` v1.15.2 and `pybind11` v2.13.6.
  - `pk_engine` with a placeholder source, `pk_tests` linking `GTest::gtest_main`, and `_pk` exposing `version() -> "0.1.0"`.
  - `CMakePresets.json` with a `wsl` preset: Ninja, binaryDir `$env{HOME}/.cache/poker_agent/build`.
  - `.gitignore`: `*.so`, `__pycache__/`, `logs/`, `.venv/`.
- [ ] **Step 4:** Write `smoke_test.cpp` (`EXPECT_EQ(1+1, 2)`) and `test_smoke.py` (`from poker_agent import _pk; assert _pk.version() == "0.1.0"`). Configure `pyproject.toml` so `pythonpath = ["python"]` and `testpaths = ["python/tests"]`.
- [ ] **Step 5:** Run `cmake --preset wsl && cmake --build --preset wsl && ctest --preset wsl && pytest`. Expected: 1 ctest pass and 1 pytest pass.
- [ ] **Step 6:** Commit: `chore: scaffold C++/Python build with gtest and pybind11`.

### Task 2: Cards

**Files:**
- Create: `cpp/engine/cards.h`, `cpp/engine/cards.cpp`, `cpp/tests/cards_test.cpp`

**Interfaces:**
- Produces, in namespace `pk`:
  - `using Card = uint8_t;` and `constexpr int kNumCards = 52;`
  - `int rank(Card)`, `int suit(Card)`, `Card make_card(int rank, int suit)`
  - `std::optional<Card> parse_card(std::string_view)` and `std::string card_str(Card)`
  - `std::vector<Card> parse_cards(std::string_view)` (concatenated, e.g. `"AsKd"`; throws `std::invalid_argument` on bad input)
  - `using CardMask = uint64_t;` (bit i = card i)

- [ ] **Step 1:** Write the tests:
  - `parse_card("As") == make_card(12,3)`
  - `card_str(make_card(0,0)) == "2c"`
  - round-trip of all 52 cards
  - `parse_card("1x")` and `parse_card("A")` → `nullopt`
  - `parse_cards("AsKd").size()==2`
  - `parse_cards("AsK")` throws
- [ ] **Step 2:** Run `ctest --preset wsl -R Cards`. Expected: FAIL (does not compile).
- [ ] **Step 3:** Implement `cards.{h,cpp}` per the interface and the Global Constraints encoding.
- [ ] **Step 4:** Run `ctest --preset wsl -R Cards`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(engine): card encoding and parsing`.

### Task 3: Hand evaluator

**Files:**
- Create: `cpp/engine/eval.h`, `cpp/engine/eval.cpp`, `cpp/tests/eval_test.cpp`

**Interfaces:**
- Consumes: `Card`, `rank`, `suit` (Task 2)
- Produces:
  - `using HandRank = uint32_t;` (higher = stronger; equal = tie)
  - `HandRank eval5(const Card c[5])` and `HandRank eval7(const Card c[7])`
  - `enum Category { HighCard=0, Pair, TwoPair, Trips, Straight, Flush, FullHouse, Quads, StraightFlush }` and `Category category(HandRank)`

- [ ] **Step 1:** Write the tests.
  - Fast:
    - wheel `A2345` < `23456`
    - `AKQJT` suited is a `StraightFlush`
    - kicker ordering: `AAKQJ` > `AAKQT`
    - a two-pair tie across suits is `==`
    - `eval7` equals the max of `eval5` over all 21 subsets, for 100,000 random hands (seeded)
  - Slow, gtest name prefix `Slow`:
    - Over all C(52,5) hands, the number of distinct `eval5` values is **7462**.
    - Over all C(52,7) hands, the category counts are: HighCard 23,294,460; Pair 58,627,800; TwoPair 31,433,400; Trips 6,461,620; Straight 6,180,020; Flush 4,047,644; FullHouse 3,473,184; Quads 224,848; StraightFlush 41,584.
- [ ] **Step 2:** Run `ctest --preset wsl -R Eval`. Expected: FAIL.
- [ ] **Step 3:** Implement `eval7` with no lookup tables:
  - Build a 13-bit rank mask per suit and a count per rank.
  - Detect flush and straight-flush from the suit masks.
  - Detect straights with a bitmask scan that includes the wheel.
  - Rank the rest by multiplicity.
  - Encode as `category << 20 | five 4-bit kickers`.
  - `eval5` shares the code.
- [ ] **Step 4:** Run `ctest --preset wsl -R Eval`. Expected: all pass, including `Slow*` (under 30 s in Release).
- [ ] **Step 5:** Commit: `feat(engine): 7-card hand evaluator`.

### Task 4: Game state and action strings

**Files:**
- Create: `cpp/engine/game.h`, `cpp/engine/game.cpp`, `cpp/tests/game_test.cpp`

**Interfaces:**
- Consumes: `Card`, `eval7` (Tasks 2–3)
- Produces:
  - `struct GameConfig { int sb = 50, bb = 100, stack = 20000; };`
  - `enum class Seat : int { BigBlind = 0, SmallBlind = 1 };`
  - `struct Action { enum Kind { Fold, Check, Call, Bet } kind; int to = 0; std::string str() const; static std::optional<Action> parse(std::string_view token); };`
  - `struct LegalActions { bool fold, check, call; int call_amount; bool bet; int min_to, max_to; };`
  - `class HandState`:
    - `explicit HandState(GameConfig = {})`
    - `bool apply(const Action&, std::string* err = nullptr)` (returns false and leaves the state unchanged if the action is illegal)
    - `LegalActions legal() const`
    - `Seat to_act() const`, `int street() const` (0..3)
    - `bool is_terminal() const`, `bool ended_by_fold() const`
    - `bool needs_runout() const` (all-in before the river)
    - `int committed(Seat) const` (hand total), `int street_committed(Seat) const`, `int pot() const`
    - `std::string action_string() const` (Slumbot format)
    - `int net_chips(Seat hero, const Card hero_hole[2], const Card villain_hole[2], const Card board[5]) const` (precondition: terminal; for a fold, the cards are ignored and may be null)
  - `std::optional<HandState> parse_action_string(std::string_view, GameConfig = {}, std::string* err = nullptr)`

- [ ] **Step 1:** Write the tests (`TEST(Game, …)`):
  - fresh state: `to_act()==SmallBlind`; `legal()` = {fold, call 50, bet min_to 200, max_to 20000}
  - `"b200"` legal, `"b150"` rejected with an error, `"b20001"` rejected
  - `"cb300c/kk/kk/kk"` terminal and not fold; pot 600
  - after `"c"`, `to_act()==BigBlind` on street 0; after `"ck"`, the preflop round is over and `street()==1`, `to_act()==BigBlind` (the big blind acts first postflop)
  - min raise after a bet: `"b200c/b300"` → `min_to == 600`
  - all-in: `"b20000c"` terminal with `needs_runout()`; `"b20000c///"` parses to the same state
  - stack-blocked raise (Review Focus 3): build a line where `min_to > max_to` and assert `legal().min_to == legal().max_to == max_to`
  - `"f"` → BB nets +50 and SB nets −50
  - showdown `net_chips` with known cards for a win, a loss and a split (split nets 0)
  - `action_string()` round-trips every string above
- [ ] **Step 2:** Run `ctest --preset wsl -R Game`. Expected: FAIL.
- [ ] **Step 3:** Implement `game.{h,cpp}` from the Global Constraints rules. A street ends when both players have acted and their street commitments are equal; `k`→`k` also ends it (for the big blind, a preflop check after a limp ends it). After an all-in call, accept trailing `/` tokens only.
- [ ] **Step 4:** Run `ctest --preset wsl -R Game`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(engine): HUNL hand state and Slumbot action strings`.

### Task 5: Equity and Python bindings

**Files:**
- Create: `cpp/engine/equity.h`, `cpp/engine/equity.cpp`, `cpp/tests/equity_test.cpp`, `cpp/bindings/pk_module.cpp`, `python/tests/test_bindings.py`

**Interfaces:**
- Consumes: Tasks 2–4
- Produces:
  - C++: `double equity_vs_random(const Card hole[2], const std::vector<Card>& board, int iters, uint64_t seed)` (the probability of winning, counting ties as ½)
  - Python `poker_agent._pk`:
    - `parse_cards(str) -> list[int]` and `card_str(int) -> str`
    - `eval7(list[int]) -> int` and `category(int) -> int`
    - `equity_vs_random(hole: list[int], board: list[int], iters: int, seed: int) -> float`
    - `class HandState` with `apply(str) -> None` (raises `ValueError` with the error text), `legal() -> dict` (keys `fold check call call_amount bet min_to max_to`), `to_act() -> int`, `street() -> int`, `is_terminal() -> bool`, `action_string() -> str`, `net_chips(hero: int, hero_hole: list[int], villain_hole: list[int] | None, board: list[int] | None) -> int`
    - `parse_action_string(str) -> HandState` (raises `ValueError`)

- [ ] **Step 1:** Write the tests:
  - C++: `AsAh` preflop vs random, 200k iters, gives 0.852 ± 0.01; `7c2d` gives 0.346 ± 0.01; a fixed seed is deterministic.
  - Python: `parse_action_string("b200c/kk/kk/kk").is_terminal()`; `HandState().apply("b150")` raises `ValueError`; `legal()["min_to"] == 200` on a fresh state; `equity_vs_random(parse_cards("AsAh"), [], 50000, 1)` is within 0.01 of 0.852.
- [ ] **Step 2:** Run `ctest --preset wsl -R Equity && pytest python/tests/test_bindings.py`. Expected: FAIL.
- [ ] **Step 3:** Implement `equity.cpp` (sample the opponent's cards and the rest of the board without replacement, using `std::mt19937_64`) and the pybind11 module.
- [ ] **Step 4:** Rebuild and run both commands. Expected: PASS.
- [ ] **Step 5:** Commit: `feat: equity estimator and pybind11 bindings`.

### Task 6: Slumbot API client

**Files:**
- Create: `python/poker_agent/slumbot_client.py`, `python/tests/test_slumbot_client.py`

**Interfaces:**
- Produces:
  - `class SlumbotError(Exception)` (it carries `.response: dict`)
  - `Post = Callable[[str, dict], dict]` (path, json → parsed json; raises `TransientHTTPError` for 429/5xx/timeout)
  - `class SlumbotClient`:
    - `__init__(self, post: Post | None = None, min_gap_s: float = 0.5, clock=time.monotonic, sleep=time.sleep)` (by default `post` uses `requests` against `https://slumbot.com` with a 30 s timeout)
    - `login_from_env(self) -> bool`
    - `new_hand(self) -> dict`
    - `act(self, incr: str) -> dict`
    - property `token: str | None`
  - Behaviour: wait so requests are ≥ `min_gap_s` apart; retry transient errors with backoff 1, 2, 4… ≤ 60 s for at most 6 tries; adopt `token` from every response; raise `SlumbotError` if `error_msg` is present.

- [ ] **Step 1:** Write the tests with a fake `post`, a fake clock and a fake sleep:
  - the token is adopted from `new_hand` and sent on `act`
  - a token that changes mid-hand is used next time
  - two back-to-back calls sleep ≥ 0.5 s in total
  - two 429s then success → sleeps include 1 and 2 and the result is returned
  - 6 transient failures → raises `TransientHTTPError`
  - `{"error_msg": "Illegal action"}` → `SlumbotError` (Review Focus 5)
  - `login_from_env` with no env vars → `False` and no request is made
- [ ] **Step 2:** Run `pytest python/tests/test_slumbot_client.py`. Expected: FAIL.
- [ ] **Step 3:** Implement `slumbot_client.py`.
- [ ] **Step 4:** Run `pytest python/tests/test_slumbot_client.py`. Expected: PASS.
- [ ] **Step 5:** Commit: `feat(client): rate-limited Slumbot API client`.

### Task 7: Bot protocol, baselines, logger, session runner

**Files:**
- Create: `python/poker_agent/bots.py`, `python/poker_agent/hand_log.py`, `python/poker_agent/play.py`, `python/tests/test_bots.py`, `python/tests/test_play.py`

**Interfaces:**
- Consumes: `_pk` (Task 5) and `SlumbotClient` (Task 6)
- Produces:
  - `@dataclass(frozen=True) class Observation: seat: int; hole: list[int]; board: list[int]; state: _pk.HandState`
  - `class Bot(Protocol): name: str; def act(self, obs: Observation) -> str` (returns an `incr` token such as `"k"`, `"c"`, `"f"` or `"b600"`)
  - Baselines:
    - `CheckCallBot` (check if possible, else call)
    - `PotBetBot` (bets/raises to the pot size, clamped to `[min_to, max_to]`)
    - `EquityBot(threshold=0.6, iters=2000, seed=0)` (raise pot if equity ≥ threshold; call if equity ≥ pot odds; else check or fold)
  - `BOTS: dict[str, Callable[[], Bot]]`
  - `class HandLog(path)` with `write(record: dict)`, appending one JSON line per hand. The record holds `ts, hand_index, bot, client_pos, hole_cards, board, bot_hole_cards, action, winnings, raw` (`raw` = the full final response).
  - `def play_hand(client, bot) -> dict` returns the record
  - `def run_session(client, bot, hands: int, log: HandLog) -> SessionStats`, with `SessionStats(hands, total_chips, bb_per_100, errors)`
  - CLI: `python -m poker_agent.play --bot checkcall --hands 100 --log logs/run.jsonl`, which prints a running bb/100 every 100 hands

- [ ] **Step 1:** Write the tests:
  - every baseline returns a token that `state.apply` accepts, across 500 random legal states built from random legal actions
  - `PotBetBot` clamps to `max_to` when the pot is larger than the stack
  - `play_hand` with a scripted fake client:
    - (a) a normal hand → the record's `winnings` matches the fake's final `winnings`
    - (b) the `new_hand` response is already terminal → zero `act` calls (Review Focus 1)
    - (c) an `act` raises `SlumbotError` → the record has `error` set, `run_session` counts it and carries on to the next hand (Review Focus 4)
  - `bb_per_100 == total_chips / 100 / hands * 100`
- [ ] **Step 2:** Run `pytest python/tests/test_bots.py python/tests/test_play.py`. Expected: FAIL.
- [ ] **Step 3:** Implement. `play_hand` rebuilds the state from the response's `action` string after every response (`parse_action_string`) and is terminal when the response contains `winnings`. Map `client_pos` to `seat` in one function `seat_from_client_pos(int) -> int`, whose mapping Task 8 confirms against live data.
- [ ] **Step 4:** Run `pytest`. Expected: all pass.
- [ ] **Step 5:** Commit: `feat: bot protocol, baselines and session runner`.

### Task 8: Live verification and fixture replay (Phase 0 gate)

**Files:**
- Create: `tests/fixtures/slumbot_hands.jsonl`, `docs/slumbot_api.md`, `python/tests/test_fixture_replay.py`
- Modify: `python/poker_agent/bots.py` (fix `seat_from_client_pos` if the live data disagrees)

**Interfaces:**
- Consumes: the CLI from Task 7

- [ ] **Step 1:** Run `python -m poker_agent.play --bot checkcall --hands 50 --log logs/probe.jsonl`. Expected: 50 hands and 0 errors. If there are errors, stop and diagnose with superpowers:systematic-debugging.
- [ ] **Step 2:** Inspect `raw` in the log and write `docs/slumbot_api.md`, recording:
  - every response field;
  - which `client_pos` is the big blind;
  - the exact all-in action-string form;
  - **whether `bot_hole_cards` appears on folds and at showdown**;
  - observed latency per request.
- [ ] **Step 3:** Run `--bot equity --hands 200`, then copy ~200 hands into `tests/fixtures/slumbot_hands.jsonl`. Cover folds, showdowns and at least one all-in; rerun with `--bot potbet` if needed.
- [ ] **Step 4:** Write `test_fixture_replay.py`. For every fixture: `parse_action_string(action)` is terminal; `net_chips` for our seat equals `winnings` (using `bot_hole_cards` when present; for a fold, no cards are needed).
- [ ] **Step 5:** Run `pytest python/tests/test_fixture_replay.py`. Expected: PASS. If not, fix the engine rule that disagrees and add a unit test for it in `game_test.cpp`.
- [ ] **Step 6:** Commit: `test: verify engine against live Slumbot hands`.
- [ ] **Step 7 (gate):** Run `python -m poker_agent.play --bot equity --hands 1000 --log logs/gate.jsonl` (about 30–60 min at ≥ 500 ms per request). Expected: `errors == 0`. Record the bb/100 in `docs/slumbot_api.md`; a large loss is expected and fine.

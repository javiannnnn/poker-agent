# Poker Agent

A Heads-Up No-Limit Hold'em (HUNL, 200bb deep, 50/100 blinds) poker AI built from scratch in **C++20**, **Python**, and **Next.js**.

## Project Goals

1. **Game-theoretic HUNL play on a modest cloud budget:** Build a strong 200bb Heads-Up No-Limit Hold'em bot capable of beating [Slumbot](https://github.com/ericgjackson/slumbot2019) via its public API with a statistically significant, pre-registered result—without overfitting to Slumbot or relying on massive cluster compute.
2. **Blueprint + real-time search (Libratus/Pluribus recipe):** Combine a large abstracted MCCFR blueprint strategy with real-time exact-card turn and river subgame solving to drive exploitability down beyond what card/betting abstractions alone can achieve.
3. **Transparent human-vs-AI play & analysis:** Provide a local web interface (`web/`) where humans can play 1v1 against the trained bot and inspect its internal decision process—action probabilities, EVs, Bayesian ranges, and real-time subgame solves—rather than treating the model as a black box.

## Training Process

Training runs end-to-end in four stages:

### 1. Card Abstraction (`pk_build_abstraction`)
Full HUNL has too many card combinations to tabulate directly, so hands are grouped into strategic buckets per street (`cpp/abstraction/`):
- **Preflop (169 buckets):** Lossless suit-isomorphic canonical hands.
- **River EHS table:** Exact Expected Hand Strength computed over all 123,156,254 canonical 7-card river hands (`river_ehs.u16`, cached and reused across abstraction builds).
- **Flop & Turn:** Earth Mover's Distance (EMD) over next-street strength histograms, clustered via k-means.
- **River:** Opponent Cluster Hand Strength (OCHS / L2), clustering hands by *which opponent hands* they beat rather than raw equity alone.

Abstractions used in this repo scale from `small` (`169,50,50,50`) → `medium1000` (`169,1000,1000,1000`) → `large4k3k1k` (`169,4000,3000,1000`) → `large8k6k2k` (`169,8000,6000,2000`).

### 2. Blueprint MCCFR Training (`pk_train` on GCP Spot VMs)
The blueprint strategy is trained with multi-threaded C++20 **External-Sampling MCCFR** (`cpp/cfr/mccfr.{h,cpp}`) over a discrete betting tree (`tiny`, `small`, `medium`, `large`, `large_lean` in `cpp/cfr/betting.cpp`):
- **Convergence & speed techniques:**
  - **Regret-based pruning** (`--prune-after 50M` with per-street `--prune-thresholds`) to skip deeply negative branches while periodically re-exploring them.
  - **Discounted regrets** (`--discount-every 50M --discount-until 10B`) to shed early noisy regrets quickly.
  - **Linear strategy weighting** (`--strategy-weight-gamma 1.0`, `--strategy-weight-period 100M`) so later, cleaner iterations carry more weight in the average strategy.
  - **2-pass PGO + LTO + `-march=native`** compilation on boot (`infra/startup.sh`), reaching ~22M iterations/sec on 90 vCPUs.
- **Fault-tolerant spot-VM orchestration (`infra/`):**
  - `pk-train` runs on a preemptible/spot VM (`c3d-highcpu-90` / `c3d-highcpu-60`) with `STOP`-on-preemption, rotating checkpoints synced to GCS every 30 minutes, and a self-enforcing hour budget (`ledger.json` + `MAX_HOURS`).
  - `pk-watch` (an always-free `e2-micro` VM) monitors the run, automatically restarts `pk-train` after preemptions, snapshots checkpoints for evaluation, and sends Telegram progress updates.

### 3. Automated Evaluation & Exploitability Tracking
- **Head-to-head snapshot battery (`pk-eval` / `cloud_eval.py`):** Evaluates snapshots against `small-v1`, heuristic baselines (`checkcall`, `potbet`, `equity`), the previous snapshot, and optional cross-run baselines (`EVAL_BASELINE`) over mirrored deals, with optional real-time search mode (`EVAL_SEARCH=1`), lazy per-opponent checkpoint pruning, `log.txt` match-level resumption across spot preemptions, and portable `-DPK_AVX2=ON` (`-O3 -mavx2 -mfma` + LTO) builds (`infra/eval_startup.sh`).
- **Multi-threaded C++ match runner (`cpp/cfr/match.{h,cpp}`, `poker_agent.match`):** Runs mirrored deals across worker threads (`--threads 0` auto-detects CPU cores) sharing the read-only `BlueprintPolicy` in memory, with per-deal `SearchPolicy` cache resets and deterministic per-deal RNG seeding.
- **Local Best Response (`lbr.py` / `pk-lbr`):** Implements Lisý & Bowling (2017) `LBR[fcpa]` to compute a lower bound on exploitability against the bot's exact 1,326-combo range on turn and river (`rounds 3-4`) or flop–river (`rounds 2-4`).
- **Slumbot evaluation (`slumbot_eval.py`):** Plays sequential matches against Slumbot's public API with rate limiting and resumable JSONL hand logs.

### 4. Real-Time Subgame Solving at Inference (`SearchPolicy`)
Once a blueprint converges within its abstraction, remaining exploitability comes from card bucketing and missing bet sizes. At play time, `SearchPolicy` (`cpp/cfr/search_policy.{h,cpp}`) layers exact-card search on top of the blueprint:
- **Preflop & Flop:** Blueprint strategy with pseudo-harmonic off-tree bet translation (`translate_low_prob`).
- **Turn (`TurnSolution`):** Depth-limited exact-card Discounted CFR on the turn with nested off-tree action insertion, evaluating river leaves using compact river-bucket remapping and lazily loaded blueprint river-subtree continuation values.
- **River (`RiverSolution`):** Exact-card Discounted CFR solved to showdown using Bayesian ranges tracked from the real hand history, with nested off-tree action insertion.
- **Zero-loss solver optimizations:** Street-root subgame caching (`has_off_tree()`) so on-tree turn/river decisions and turn-to-river range transitions reuse a single solve per street, zero-reach terminal/leaf shortcuts, zero-prob hero river-subtree pruning, and single-pass showdown sweeps.

## Benchmarks

### `large-lean-v1`

Blueprint `large-lean-v1` (`large4k3k1k` × `large_lean`, ~3.63T MCCFR iterations over 50.3h on `c3d-highcpu-90`):

**Head-to-head (snapshot `large-lean-v1-3`):**
| Opponent | Hands | Win Rate |
| :--- | :--- | :--- |
| `small-v1` blueprint (2 seeds pooled) | 400,000 | `+14.14 ± 3.72 bb/100` |
| `checkcall` heuristic | 20,000 | `+190.19 ± 23.53 bb/100` |
| `potbet` heuristic | 20,000 | `+433.49 ± 78.74 bb/100` |
| `equity` heuristic | 20,000 | `+134.81 ± 38.43 bb/100` |

**Local Best Response (`LBR[fcpa, rounds 3-4]` exploitability lower bound):**
| Mode | Hands | LBR Win Rate (lower = less exploitable) |
| :--- | :--- | :--- |
| Blueprint-only | 10,000 | `+237.9 ± 51.9 bb/100` |
| River-only search (`RiverSolution`) | 4,000 | `+214.3 ± 77.0 bb/100` |
| Turn + River search (`TurnSolution` + `RiverSolution`) | 2,000 | `+142.7 ± 129.7 bb/100` |

### `large-lean-v2` (In Progress)

Blueprint `large-lean-v2` (`large8k6k2k` × `large_lean`, `2.37B` infoset-actions, `29.3 GB`, training on `c3d-highcpu-60`; `851.7B` iterations logged at `37.4h / 135h` budget):

**Head-to-head (blueprint-only snapshot `large-lean-v2-5`):**
| Opponent | Hands | Win Rate |
| :--- | :--- | :--- |
| `large-lean-v1-3` blueprint (2 seeds pooled) | 1,000,000 | `+3.22 ± 2.14 bb/100` |
| `small-v1` blueprint (2 seeds pooled) | 400,000 | `+14.53 ± 3.76 bb/100` |
| `checkcall` heuristic | 20,000 | `+210.17 ± 23.52 bb/100` |
| `potbet` heuristic | 20,000 | `+376.90 ± 77.82 bb/100` |
| `equity` heuristic | 20,000 | `+125.23 ± 38.24 bb/100` |

1M-hand progression vs `large-lean-v1-3` across `v2-1` → `v2-5`: `+1.67` → `+1.47` → `+1.78` → `+2.20` → **`+3.22 bb/100`**.

## Repository Layout

```text
cpp/
  engine/        HUNL game state, hand evaluator, equity
  abstraction/   Card isomorphism, EHS/OCHS features, k-means bucketing
  cfr/           Betting trees, MCCFR trainer, checkpoints, blueprint & search solvers, multi-threaded match runner
  bindings/      pybind11 `_pk` Python extension
  tools/         `pk_train`, `pk_build_abstraction`
  tests/         GoogleTest suite (`pk_tests`)
python/
  poker_agent/   Bots, match runner, LBR, Slumbot client, cloud runners, web API server
  tests/         pytest suite
infra/           GCP spot VM scripts (training, watcher, eval VM, LBR VM)
web/             Next.js Play & Analysis UI
docs/            Design plan, abstraction builds, blueprint & GCP run notes
```

## Getting Started

### Prerequisites
- Linux / WSL2 with C++20 compiler (`g++`), CMake ≥ 3.24, Ninja, OpenMP
- Python ≥ 3.12 (`pip install -e ".[dev]"`)
- Node.js (for `web/`)

### Build & Test
```bash
cmake --preset wsl
cmake --build --preset wsl
ctest --preset wsl
pytest
```

### Build an Abstraction & Train Locally
```bash
~/.cache/poker_agent/build/pk_build_abstraction --name small --k 169,50,50,50

~/.cache/poker_agent/build/pk_train \
  --name small-v1 \
  --abstraction ~/.cache/poker_agent/abstraction/small \
  --betting small \
  --minutes 10 \
  --out ~/.cache/poker_agent/blueprints/small-v1
```

### Evaluate Locally
```bash
# Head-to-head match (0 threads = auto-detect CPU cores)
python -m poker_agent.match \
  --a blueprint:~/.cache/poker_agent/blueprints/small-v1@~/.cache/poker_agent/abstraction/small@small \
  --b checkcall --deals 5000 --seed 1 --threads 0

# Local Best Response (LBR) exploitability check
python -m poker_agent.lbr \
  --bot search:~/.cache/poker_agent/blueprints/small-v1@~/.cache/poker_agent/abstraction/small@small \
  --deals 1000 --rounds 3-4 --workers 4
```

### Run the Web UI
```bash
# Terminal 1: Python/C++ backend
python -m poker_agent.web_server

# Terminal 2: Next.js frontend
cd web && npm install && npm run dev
```

## Cloud Training & Evaluation (GCP)

See [`infra/README.md`](infra/README.md) for the full spot-VM workflow and [`docs/gcp_run.md`](docs/gcp_run.md) for LBR and Slumbot cloud evaluation details.

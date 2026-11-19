# Poker Agent: Plan to Beat Slumbot

**Goal:** a heads-up no-limit hold'em bot that wins against Slumbot (via its public API) with a
statistically significant, pre-registered result. Portfolio piece; the win must be *legit*:
game-theoretic play, no tuning on the final evaluation data, one declared run reported as-is.

**Budget:** ~250 SGD (≈ 185–195 USD) of GCP credits. Cloud is used only for the blueprint
training run. Development, real-time search and the evaluation match run locally (free).

---

## 1. What we're up against

| Fact | Source / status |
|---|---|
| Slumbot is a large precomputed CFR strategy (2017/2019 versions open source: `github.com/ericgjackson/slumbot2017`, `slumbot2019`, MIT) | Confirmed (repos exist) |
| Slumbot is static: it does not adapt to us | Well known |
| Game: HUNL, 200bb deep, 50/100 blinds, 20,000 stacks, reset every hand | Confirmed by community sample client (Gongsta/Poker-AI) |
| API: `POST /api/new_hand {token?}`, `POST /api/act {token, incr}`, tokens `k c f bN` | Community code; confirm live in Phase 0 |
| Politeness: **one sequential session, ≥ 500 ms between requests**, back off when overloaded | A user's plan in slumbot2019 issue #49, approved by the maintainer ("Your plan sounds fine"). We adopt it. |
| Per-action timeout (one dataset mentions ~5 s) | **Verify in Phase 0** |
| Whether Slumbot's hole cards are revealed when a hand ends in a fold | **Verify in Phase 0**: decides whether full AIVAT is possible |

**Reference results against Slumbot:**
- Ruse / GTO Wizard AI: **+19.4 ± 4.1 bb/100 over 150k hands**: blueprint + real-time search, big compute.
- AlphaHoldem (AAAI 2022): **≈ +11.2 bb/100 over 100k hands**: end-to-end self-play RL, cheap inference.

Calibration: ±4.1 bb/100 (95% CI) over 150k hands implies a standard deviation of roughly
**80 bb/100**. That number drives the whole evaluation design (§6).

**Realistic target:** +5 to +10 bb/100 with the lower end of the 95% CI above zero.

---

## 2. Approach

**Chosen: abstracted MCCFR blueprint + real-time subgame solving** (the Libratus/Pluribus recipe).

- Proven to beat Slumbot-class bots.
- CPU-bound, which fits the budget: Pluribus's blueprint reportedly cost ~$144 of cloud compute,
  and it was 6-max. A heads-up blueprint with modest abstraction is smaller.
- Search fixes the blueprint's two biggest weaknesses: coarse card buckets and off-tree bet sizes.
  Slumbot will make bets outside our abstraction, so we must handle them.

**Considered and rejected:**
- **AlphaHoldem-style end-to-end RL:** cheap at inference, but training is GPU-heavy and finicky,
  the result is weaker than search, and it's harder to verify (no exploitability measure).
- **DeepStack/ReBeL value networks:** the training-data generation (millions of solved subgames)
  is far beyond 190 USD. Kept as a stretch goal only.
- **Pure exploitation of Slumbot's leaks:** cheaper, but it isn't the "legit" win we want.

**Language:** C++20 (CMake) for engine, CFR and search; Python for the API client, orchestration
and analysis, bound via pybind11. Python MCCFR would not converge within the budget.
`slumbot2019` is C++, so it's a useful reference to read (we write our own implementation).

**Dev environment:** WSL2 (Ubuntu) on the Windows machine, so local builds match the GCP Linux VMs.

---

## 3. Architecture

```
poker_agent/
  engine/          C++: game state, legal actions, 7-card evaluator, ACPC-style action strings
  abstraction/     C++: card bucketing (EHS / potential-aware k-means), betting tree builder
  cfr/             C++: MCCFR blueprint trainer (multi-threaded, checkpointing)
  search/          C++: real-time subgame solver (DCFR/CFR+), off-tree action handling
  bindings/        pybind11 module exposing Bot.act(state) to Python
  client/          Python: Slumbot API client, session runner, hand logger
  eval/            Python: local yardsticks (LBR, head-to-head), AIVAT / variance reduction, reports
  infra/           GCP scripts: VM create/teardown, GCS checkpoint sync, budget alerts
  docs/
```

### 3.1 Engine
- Game state, legal actions and pot/stack math for 200bb HUNL. Parse and emit Slumbot's action strings.
- Fast 7-card hand evaluator: lookup-table based. Using an existing MIT evaluator such as OMPEval is acceptable; it isn't the interesting part.
- Heavy unit tests, including round-tripping real Slumbot hand histories. Engine bugs silently poison everything downstream.

### 3.2 Abstraction
- **Cards (imperfect recall):**
  - Preflop: 169 lossless classes.
  - Flop and turn: potential-aware buckets (k-means with earth mover's distance on equity histograms).
  - River: buckets on opponent-cluster hand strength (OCHS).
  - Start around 200 buckets per street. Size the final count from the memory budget (§5).
- **Bets (blueprint):**
  - Preflop: a few open and 3-bet sizes.
  - Postflop, first bet: {33%, 75%, 125% pot, all-in}.
  - Raises: fewer sizes, with the number of raises per street capped.
  - The real-time search adds finer sizes later, so the blueprint stays coarse.

### 3.3 Blueprint (MCCFR)
- External-sampling MCCFR with linear weighting and negative-regret pruning (Pluribus-style).
- Store int32 regrets. Keep an average strategy only where it's needed (preflop); elsewhere use snapshots of the current strategy.
- Multi-threaded lock-free updates. Checkpoint to GCS every ~30 min, because spot VMs get preempted.
- Track exploitability in the abstract game. A full best response is affordable at coarse abstraction, plus a sampled best response at full scale.

### 3.4 Real-time search
- Built in this order:
  1. **River:** solve the subgame to the end, using our blueprint ranges for both players.
  2. **Turn:** solve to the end with river buckets.
  3. **Flop:** depth-limited solving, with blueprint continuation strategies at the leaves (Brown & Sandholm 2018, depth-limited solving).
- **Off-tree bets:** insert the actual bet size into the subgame and re-solve (nested subgame solving). Use pseudo-harmonic action translation as the fallback when time runs out.
- Preflop uses the blueprint only, plus translation for off-tree sizes.
- Hard time budget per decision, tuned to fit both the API timeout and the throughput math in §6.

---

## 4. Milestones and go/no-go gates

Each phase ends with a gate. If a gate fails, take its fallback rather than stalling.

### Phase 0: Verify and set up (≈ 1 week)
- [ ] Reach the Slumbot API with a check/call bot. Confirm stacks, blinds, action grammar, timeout,
      rate limits, concurrent sessions, and **whether bot cards are revealed on folds**.
- [ ] GCP account check: credit type (free-trial credits often cap concurrent vCPUs and block
      GPUs/spot until billing is upgraded). Request spot vCPU quota for a 64-vCPU machine in a cheap
      region (e.g. us-central1; Singapore tends to cost more). Set budget alerts at 25/50/75/90%.
- [ ] Repo scaffold, CMake, CI with unit tests, WSL2 toolchain.
- **Gate:** API behaviour documented in `docs/slumbot_api.md`; quota granted.
- **Fallback:** if spot quota is denied, plan around smaller on-demand machines or a longer local run.

### Phase 1: Engine and harness (≈ 1–2 weeks)
- [ ] Engine, evaluator, action-string parser/serializer.
- [ ] Python client logs every hand (JSON lines) and runs N sessions in parallel if allowed.
- [ ] Baseline bots: check/call, raise-always, an equity-threshold heuristic.
- **Gate:** 1,000 error-free hands against Slumbot from the heuristic bot (expect it to lose badly; that's fine).

### Phase 2: Small-scale blueprint, locally (≈ 2–3 weeks)
- [ ] Bucketing pipeline and betting tree builder.
- [ ] MCCFR on a coarse abstraction (e.g. 50 buckets per street, 2 sizes) on the local machine.
- [ ] Local yardsticks: abstract-game exploitability, **local best response (LBR)**,
      head-to-head against the baselines and earlier checkpoints.
- [ ] Measure iterations/sec and memory per information set, then extrapolate cost to full scale.
- **Gate:** exploitability falls steadily; the small blueprint beats all baselines; the cost
  extrapolation fits ≤ ~110 USD.
- **Fallback:** shrink the abstraction until it fits.

### Phase 3: Full blueprint on GCP (≈ 1 week of wall-clock)
- [ ] Short calibration run (~10–15 USD) on the target VM to confirm throughput.
- [ ] Main run with GCS checkpoints, automatic restart after preemption, and a hard stop at the budget line.
- [ ] Download the final strategy and compress or quantize it to a size the local machine can load.
- **Gate:** LBR and head-to-head clearly better than the Phase 2 blueprint.
- **Fallback:** if credits run low, stop early. MCCFR gives a usable strategy at any checkpoint.

### Phase 4: Real-time search (≈ 3–4 weeks)
- [ ] River solver, then turn, then depth-limited flop. Add off-tree handling.
- [ ] Each addition must beat the previous version head-to-head locally and must not worsen LBR.
- [ ] Fit decision time inside the API timeout with a safety margin. Fall back to the blueprint
      action if the clock runs out.
- [ ] Small Slumbot probe runs (≤ 5k hands) as a smoke test only. These are *not* tuning data.
- **Gate:** search version beats the blueprint-only version locally with significance.
- **Fallback:** ship blueprint + river/turn search only.

### Phase 5: Final evaluation (≈ 1–2 weeks)
- [ ] **Pre-register** in `docs/final_eval.md`, committed *before* the run:
  - the bot's git hash and strategy-file hash;
  - the hand count N;
  - the primary metric (raw bb/100, plus the variance-reduced estimate);
  - the confidence-interval method.
- [ ] Run the match and report the single result as-is, win or lose.
- [ ] Write-up: approach, compute spent, local yardsticks, final result with CI, honest limitations.

Rough total: **10–14 weeks part-time.**

---

## 5. Budget (≈ 190 USD)

Check current spot prices in the console before committing; the figures below are planning estimates.

**Available compute:** 96 vCPUs are already available (user, 2026-11-19). This replaces the 64-vCPU
assumption below; Phase 2's cost extrapolation should use 96.

| Item | Estimate | Notes |
|---|---|---|
| Development, search, evaluation | 0 | Local machine |
| Calibration runs (Phase 3) | 10–15 USD | Short runs on the target VM |
| Main blueprint run | 90–110 USD | e.g. a 64-vCPU high-memory spot VM for ~4–5 days |
| GCS storage and egress | ~5 USD | Checkpoints; compress before download |
| **Reserve** | **~45 USD (≈ 25%)** | For a re-run after a bug. Don't spend it on the first try. |

**Memory sizing:**
- Approximate memory = info sets × actions × 4 bytes (regrets) + average-strategy storage.
- Choose bucket counts so the total fits the VM with ~30% headroom.
- Phase 2 measures the real per-info-set cost; don't guess.

**Guardrails:**
- Budget alerts, plus an `infra/` script that stops the VM at a credit threshold.
- Never leave idle VMs running.
- Do all bucketing and other preprocessing locally where possible.

---

## 6. Evaluation design (the binding constraint)

**How many hands?** With an SD of ~80 bb/100 per hand-block:

| True edge | Hands for a 95% CI excluding 0 (raw) | With ~2× SD reduction |
|---|---|---|
| +10 bb/100 | ~25k | ~6k |
| +5 bb/100 | ~100k | ~25k |
| +3 bb/100 | ~280k | ~70k |

**How long does that take?** Per-hand time ≈ our decisions per hand (~3–4) × (search time + API round
trip) + Slumbot's own time.
- At ~2 s of search per decision: roughly 8–10 s per hand, or ~400 hands/hour.
- We run **one session only** (see §1), so 100k hands takes ~250 hours (~10 days) of wall-clock.
- That makes the luck-cancelling variance reduction and **search only where it pays off**
  (turn/river, off-tree spots) essential. Target ≤ 1 s average search per decision, so the final
  match fits in ~1 week.
- Phase 0 measures the real numbers; set the search time budget from this table.

**Variance reduction:**
- If Slumbot's cards are always revealed: implement **AIVAT** (unbiased, multi-fold variance reduction).
- If not, the fallback is:
  - **all-in EV adjustment**, plus
  - chance-node corrections on board cards for hands that reach showdown.
- Report the raw result alongside the adjusted one either way.

**Legitimacy rules:**
- Develop against local yardsticks (LBR, exploitability, head-to-head), never against Slumbot results.
- Keep Slumbot probe runs small and use them only for smoke tests.
- Freeze the bot and pre-register before the final match.
- Report the one declared run, not the best of several.
- Publish hand logs and evaluation code so others can reproduce the analysis.

---

## 7. Risks

| Risk | Mitigation |
|---|---|
| Engine/rules bug corrupts training | Exhaustive unit tests; replay real Slumbot histories through the engine |
| Blueprint doesn't fit memory/budget | Phase 2 extrapolation gate; shrink the abstraction |
| Spot preemption loses progress | 30-min GCS checkpoints, auto-resume |
| Search too slow for the API timeout or throughput | Hard time budget, blueprint fallback, search only on later streets |
| Off-tree bets exploit translation | Nested subgame solving with the actual size |
| Not enough hands for significance | Parallel sessions, AIVAT, start the final run early enough |
| API changes or goes down | Log everything; check the API in Phase 0 and before Phase 5 |

## 8. Stretch goals
- A small value network for flop leaf evaluation, replacing continuation strategies.
- A public web demo where humans can play the bot.
- Open-source release with a write-up comparing against `slumbot2019`.

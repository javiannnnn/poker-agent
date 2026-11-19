# Small blueprint (Phase 2) results and GCP cost extrapolation

Run date: 2026-11-19. Machine: local WSL2 Ubuntu, 14 logical cores, 7 GB RAM.

## Configuration

| Item | Value |
|---|---|
| Card abstraction | `small`: 169 preflop / 50 flop / 50 turn / 50 river buckets (see `docs/abstraction.md`) |
| Betting abstraction | `small`: preflop open {0.5, 1.0} pot, raise {1.0}, cap 3; postflop bet {0.33, 0.75, 1.25}, raise {1.0}, cap 2; all-in always offered |
| Tree | 72,234 nodes; decision actions per street: preflop 81, flop 968, turn 9,272, river 61,912 |
| Infoset-actions | 3,621,289 (= 169 × 81 + 50 × 72,152) |
| `memory_bytes` | 43.5 MB (12 bytes per infoset-action: float regret + double strategy sum) |
| Peak RSS (`pk_train`) | 362 MB (mostly the card-abstraction tables) |
| Algorithm | External-sampling MCCFR, linear discounting to 5e7 iterations, 14 hogwild threads |

## Training

| Phase | Wall time | Iterations at end | Throughput |
|---|---|---|---|
| Fresh, 30 min | 30:05 | 526,905,797 | 292k it/s |
| Resumed, 90 min | 1:30:04 | 2,327,549,996 | 333k it/s (over the resumed segment) |

Every checkpoint (every 15 minutes) reported 0 non-finite values. The resume from `checkpoint.bin`
was exact: iteration count, discounts and RNG states carried over.

Per-thread throughput: about 21–24k it/s.

## Matches (final blueprint as player A, mirrored deals)

| Opponent | Deals (hands) | bb/100 | 95% CI | Gate |
|---|---|---|---|---|
| `checkcall` | 10,000 (20,000) | +188.13 | ± 17.61 | > 0, CI excludes 0 — pass |
| `potbet` | 10,000 (20,000) | +481.32 | ± 77.04 | > 0, CI excludes 0 — pass |
| `equity` | 10,000 (20,000) | +197.71 | ± 38.09 | > 0, CI excludes 0 — pass |
| 30-minute checkpoint | 10,000 (20,000), seed 7 | −6.05 | ± 13.01 | inconclusive |
| 30-minute checkpoint | 100,000 (200,000), seed 11 | +5.68 | ± 4.11 | ≥ 0 — pass |
| 30-minute checkpoint | 100,000 (200,000), seed 12 | +3.54 | ± 4.10 | ≥ 0 — pass |

The 10,000-deal match against the 30-minute checkpoint was too noisy to read. Matches cost
seconds, so two 100,000-deal matches were added. Pooled, the final blueprint beats its
30-minute self by about +4.6 ± 2.9 bb/100: the extra training helps, modestly, as expected
from a coarse abstraction approaching convergence.

These baselines are weak. Beating them shows the pipeline works end to end. It does not
predict the result against Slumbot.

## Extrapolation to the full blueprint

### Memory

Infoset-actions = 169 × (preflop actions) + B × (postflop actions), where B is the number of
postflop buckets per street. At 12 bytes each:

| Betting tree | Postflop actions | B = 200 | B = 500 | B = 1000 | B = 5000 |
|---|---|---|---|---|---|
| `small` (72k nodes) | 72,152 | 14.4M IA, 0.17 GB | 36.1M, 0.43 GB | 72.2M, 0.87 GB | 361M, 4.3 GB |
| `medium` candidate (466k nodes) | 465,640 | 93.1M IA, 1.1 GB | 233M, 2.8 GB | 466M, 5.6 GB | 2.33B, 28 GB |

The `medium` candidate (measured by building the tree, not trained):
- preflop open {0.5, 1, 2} pot, raise {0.75, 1.5}, cap 4;
- postflop bet {0.33, 0.66, 1, 1.5}, raise {0.75, 1.5}, cap 3.

**Memory is not the constraint.** Even 5,000 postflop buckets on the medium tree fits a 56-vCPU
high-memory machine. The real limit is how many iterations each infoset-action gets.

### Throughput

The measured rate is 333k it/s on 14 threads (about 24k per thread).
- **56 vCPUs:** about 1.3M it/s, scaling linearly per vCPU, which hogwild MCCFR roughly does.
- **96 vCPUs:** about 2.3M it/s.

Caveats:
- Local cores and GCP vCPUs differ.
- A wider tree costs more per iteration (more actions at the traverser's nodes, more cache misses).
- This estimate assumes the medium tree is **3× slower per iteration**. The Phase 3 calibration
  run measures the real figure.

### Price (console figure, 2026-11-19)

The user read about **2.10/hr for C2D in the console**. That is more than twice the third-party
snapshot below. Two things to confirm:
- whether 2.10 is SGD or USD;
- whether it is the Spot provisioning price, since spot is usually 60–90% below on-demand.

Budget for the main run: about 130 SGD (≈ 100 USD).

| Assumption | Hours | Iterations (medium tree, ×3 cost, 56 vCPU) |
|---|---|---|
| 2.10 SGD/hr | ~62 h | ~9.9e10 |
| 2.10 USD/hr | ~48 h | ~7.7e10 |

Iterations per infoset-action on the medium tree:

| Assumption | B = 200 (93M IA) | B = 300 (140M IA) | B = 500 (233M IA) |
|---|---|---|---|
| 2.10 SGD/hr | ~1,060 | ~710 | ~425 |
| 2.10 USD/hr | ~825 | ~550 | ~330 |

**Revised recommendation at this price:** the medium tree with **B = 300** postflop buckets
(140M infoset-actions, 1.7 GB). That stays near the ~640 iterations per infoset-action that
worked locally. Drop to B = 200 if the price turns out to be USD.

The strategy needs under 2 GB, so the cheapest shape that works is fine. Compare cost per
vCPU-hour in the console across:
- `c2d-highcpu-56`;
- `t2d-standard-60` (one physical core per vCPU, which suits CPU-bound MCCFR);
- `n2d-highcpu-96`.

### Earlier third-party price (superseded)

A Holori snapshot gives **c2d-highmem-56 spot in us-central1 at $0.9073/hr** (on-demand $3.4292/hr).
No spot price was found for N2D-96.

These are third-party figures. Read the real price from the GCP console or Cloud Billing price
list before any spend, per the project rule. The table below is planning-grade only.

| Machine | Spot $/hr | Hours for 100 USD | Iterations (small tree) | Iterations (medium tree, ×3 cost) |
|---|---|---|---|---|
| c2d-highmem-56 | 0.9073 (unverified) | 110 h (4.6 days) | 5.3e11 | 1.8e11 |

### Convergence budget

Iterations per infoset-action is a convergence measure. The 2-hour small run reached about
**640** (2.33e9 / 3.62e6), and that was enough to keep improving against its 30-minute self.

| Configuration | Infoset-actions | Iterations per IA at 1.8e11 |
|---|---|---|
| medium tree, B = 200 | 93M | ~1,900 |
| medium tree, B = 500 | 233M | ~770 |
| medium tree, B = 1000 | 466M | ~390 |

## Recommendation (input to the GCP plan)

- **Superseded by the console price above:** use B = 300 (or B = 200 if the price is in USD).
  The 500-bucket reasoning below assumed $0.91/hr.
- **Configuration:** the medium betting tree with **500 postflop buckets per street**.
  - That gives 233M infoset-actions (2.8 GB) and about 770 iterations per infoset-action for
    about 100 USD, a bit more than the small run that converged usefully.
  - The 500-bucket card abstraction is built locally. The 50-bucket build took 48.5 min, and
    k-means cost grows with k, so budget an overnight run.
  - A `medium` preset has to be added to `BettingAbstraction::preset`.
- **Machine:** a 56-vCPU C2D spot VM in us-central1.
  - It needs under 4 GB of the strategy memory, so `c2d-standard-56` or `c2d-highcpu-56` may
    be cheaper than highmem. Pick the cheapest in the console with ≥ 16 GB RAM.
  - N2D-96 would be about 1.7× faster but needs the N2D quota raised from 16 to 96 vCPUs.
    Switch to it only if the console shows a lower cost per iteration.
- **Calibration:** run 1 hour (about 1 USD) on the target VM first. Re-derive iterations per
  dollar from the measured rate before starting the main run.

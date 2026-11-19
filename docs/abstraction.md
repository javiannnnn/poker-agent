# Card abstraction builds

## `small` (2026-11-19)

Command: `pk_build_abstraction --name small --k 169,50,50,50 --threads 14`.
Built at commit `4de62c5`. The review fixes in `bc51a11` don't change the bucket output.

Machine: WSL2 Ubuntu, 14 threads, 7 GB RAM.

Output: `~/.cache/poker_agent/abstraction/small/` (≈ 520 MB, not in git).

| Step | Finished at (wall clock) | Notes |
|---|---|---|
| River EHS table (123,156,254 indices, exact) | 24.7 min | Reusable by any later build |
| Flop buckets (1,286,792 indices, all fitted, EMD) | 26.2 min | |
| Turn buckets (13,960,050 indices, 2M sample, EMD) | 27.5 min | |
| River buckets (123,156,254 indices, 2M sample, OCHS / L2) | 48.5 min | |
| **Total** | **48.5 min** | 40,172 CPU-seconds; peak RSS **640 MB** |

The plan targeted under 45 minutes. The run took 48.5, partly because tests and a code review were running on the same cores at the same time. Peak memory was well under the 3 GB limit.

### Bucket sizes (number of isomorphism classes per bucket)

| Street | k | Empty buckets | Smallest | Largest |
|---|---|---|---|---|
| Preflop | 169 | 0 | lossless | lossless |
| Flop | 50 | 0 | 6,516 | 62,584 |
| Turn | 50 | 0 | 57,387 | 626,157 |
| River | 50 | 0 | 680,250 | 8,955,059 |

### River bucket quality

Mean river EHS per bucket, sorted:

0.021 0.056 0.093 0.109 0.143 0.143 0.171 0.208 0.216 0.225 0.261 0.264 0.271 0.277 0.318 0.326
0.336 0.348 0.376 0.393 0.404 0.406 0.437 0.437 0.449 0.454 0.457 0.511 0.521 0.561 0.573 0.579
0.579 0.593 0.601 0.605 0.606 0.623 0.703 0.710 0.711 0.719 0.730 0.738 0.810 0.824 0.838 0.903
0.904 0.972

- The spread of EHS within a bucket is small: median standard deviation 0.039, largest 0.060.
- Some buckets have near-identical mean EHS (for example 0.143 and 0.143). That's expected: OCHS splits hands of equal overall strength by *which opponent hands* they beat.
- The overall mean EHS is 0.503. It's slightly above 0.5 because isomorphism classes aren't weighted by how many raw deals they represent (see the Task 5 ruling).

## `medium500` (2026-11-19)

Command: `pk_build_abstraction --name medium500 --k 169,500,500,500 --threads 14`, built at
commit `7a88414`.

- Machine: same as `small` (WSL2, 14 threads).
- Output: `~/.cache/poker_agent/abstraction/medium500/`, 499 MB, not in git.
- Staged to `gs://$BUCKET/abstraction/medium500/` for the GCP run.

| Step | Finished at (wall clock) | Notes |
|---|---|---|
| River EHS table | 17.3 min | |
| Flop buckets (1,286,792 indices, all fitted, EMD) | 21.9 min | |
| Turn buckets (13,960,050 indices, 2M sample, EMD) | 27.1 min | |
| River buckets (123,156,254 indices, 2M sample, OCHS / L2) | 46.6 min | |
| **Total** | **46.6 min** | peak RSS **653 MB** |

Ten times the buckets cost about the same wall time as `small`: assignment isn't the bottleneck.

| Street | k | Empty buckets | Smallest | Largest |
|---|---|---|---|---|
| Preflop | 169 | 0 | lossless | lossless |
| Flop | 500 | 0 | 147 | 9,708 |
| Turn | 500 | 0 | 1,951 | 191,798 |
| River | 500 | 0 | 42,157 | 2,770,973 |

## `medium1000` (2026-11-19), used for the main GCP run

Command: `pk_build_abstraction --name medium1000 --k 169,1000,1000,1000 --threads 14`.

- Output: 499 MB.
- Staged to `gs://$BUCKET/abstraction/medium1000/`.

| Step | Finished at (wall clock) |
|---|---|
| River EHS table | 14.6 min |
| Flop buckets (all fitted, EMD) | 21.7 min |
| Turn buckets (2M sample, EMD) | 28.9 min |
| River buckets (2M sample, OCHS / L2) | 46.9 min |
| **Total** | **46.9 min**, peak RSS **653 MB** |

| Street | k | Empty buckets | Smallest | Largest |
|---|---|---|---|---|
| Preflop | 169 | 0 | lossless | lossless |
| Flop | 1000 | 0 | 99 | 5,275 |
| Turn | 1000 | 0 | 637 | 149,746 |
| River | 1000 | 0 | 12,317 | 2,468,622 |

# GCP blueprint run

## Calibration (2026-11-19)

Setup:
- **VM:** `c2d-highmem-56` spot, us-central1-a; Ubuntu 24.04; `pk_train` built on the VM with `PK_NATIVE`.
- **Training:** `medium` betting tree × `medium500` abstraction (232,902,641 infoset-actions, 2.79 GB strategy memory).
- **Flags:** `--threads 56 --prune-after 50000000 --prune-threshold -1e7 --strategy-every 8`.
- **Run settings:** `RUN=calib`, `MAX_HOURS=1`, source `a137496`.

| Check | Result |
|---|---|
| Boot → training | Startup script finished in 75 s (apt, build, abstraction download) |
| Speed, first 30 min | 1.40M it/s average (pruning starts at 50M iterations) |
| Speed after resume (pruning active) | **2.42M it/s** |
| Iterations | 5,799,935,245 in about 52 min of training; 0 non-finite at every checkpoint |
| Checkpoint | 2.8 GB; local save + GCS upload a few seconds after each 30-min mark |
| Forced stop (`gcloud compute instances stop`, same signal as preemption) | Clean shutdown in 55 s; the ledger flushed; the watcher restarted the VM about 2 min later |
| Resume | `resumed at iteration 2513232871` (the 30-min checkpoint) |
| Checkpoint at stop | **Not written**: no `[signal]` line. Saving 2.8 GB doesn't fit the shutdown window, so the work since the last periodic checkpoint was lost (about 8 min) |
| Budget stop | The ledger reached 3,651 s (1.014 h, including the 60 s restart allowance). The VM uploaded `DONE` and powered itself off; the watcher printed `done` and exited |
| Cost | about 0.92 USD of VM time at 0.91/h (ledger); boot overhead adds about 2 min |

SSH did not work during training: the TCP connection opened but no SSH banner arrived, most
likely because 56 busy threads starved sshd. Fixed for the main run in `e2def02` (training
unit at `Nice=10`).

### Projection for the main run (110 h at about 0.91/h ≈ 100 USD)

- At the post-pruning rate of 2.42M it/s: about **9.6e11 iterations**, roughly **4,100 iterations per infoset-action**.
- That's 6.4× the 640 that the local `small-v1` reached.
- The Task 2/6 gate (≥ 500) passes by a wide margin.

Preemption cost: each preemption loses up to one checkpoint interval of work. The main run
uses 15-minute checkpoints, so at most 15 minutes per preemption; a save pauses training for
a few seconds every 15 minutes.

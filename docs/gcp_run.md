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

## Main run `medium1000-v1` (started 2026-11-19 18:30 local)

Setup:
- `medium` tree × `medium1000` abstraction: 465,722,641 infoset-actions, 5.59 GB.
- 56 threads, same `TRAIN_FLAGS` as the calibration, 15-min checkpoints, `MAX_HOURS=110`.
- Source `16371d4`.

| Checkpoint | Iteration | Average it/s | Non-finite |
|---|---|---|---|
| 15 min | 953,206,762 | 1.05M | 0 |
| 30 min | 2,107,827,279 | 1.16M | 0 |

### Cloud watcher (`pk-watch`, e2-micro, from `e7f2553`)

- It replaces the laptop watcher from 18:52, and reports through the serial console.
- **Drill at 11:01 UTC:**
  - `gcloud compute instances stop pk-train` right after the 30-min checkpoint;
  - the VM was `TERMINATED` at 11:02:01;
  - `pk-watch` logged `started` at 11:03:08;
  - `pk-train` was `RUNNING` at 11:03:43.
- So the custom role (`compute.instances.get/start/stop`) is enough, and Private Google Access works.

### Mid-run snapshot evaluation (2026-11-20)

- **Snapshot:** iteration 253,383,035,862 (about 544 per infoset-action), 13.9 h into the
  budget. It was copied server-side to `gs://$BUCKET/snapshots/medium1000-v1/checkpoint.bin`
  first, because a direct download of the live `checkpoint.bin` stalled when the VM overwrote it mid-transfer.
- **Matches:** `match.py` with per-bot specs (`blueprint:<dir>@<abs>@<betting>`, `b977006`).
- **Memory:** loading peaks at 5.8 GB resident, so WSL needs more than its default limit
  (raised to 12 GB in `.wslconfig`).

| Opponent | Deals (hands) | bb/100 | 95% CI |
|---|---|---|---|
| `small-v1`, seed 1 | 100,000 (200,000) | +11.41 | ± 5.74 |
| `small-v1`, seed 2 | 100,000 (200,000) | +9.72 | ± 5.66 |
| `checkcall` | 10,000 (20,000) | +226.10 | ± 23.45 |
| `potbet` | 10,000 (20,000) | +342.78 | ± 80.45 |
| `equity` | 10,000 (20,000) | +139.07 | ± 39.32 |

Reading:
- Pooled, the snapshot beats `small-v1` by about +10.6 ± 4.0 bb/100.
- Each seed alone already meets the Task 7 gate (200,000 hands, CI excluding 0), and all
  baselines are beaten.
- Against `potbet` and `equity`, the margin is smaller than `small-v1`'s (+481, +198). An
  equilibrium-style strategy isn't built to maximise winnings against weak bots, and the
  `medium` tree differs, so this is not a warning sign. The final checkpoint gets the same table.

Second snapshot (iteration 270,966,660,425, at `gs://$BUCKET/snapshots/medium1000-v1-2/`), with the same matches:

| Opponent | Deals (hands) | bb/100 | 95% CI |
|---|---|---|---|
| `small-v1`, seed 1 | 100,000 (200,000) | +10.08 | ± 5.79 |
| `small-v1`, seed 2 | 100,000 (200,000) | +9.06 | ± 5.67 |
| `checkcall` | 10,000 (20,000) | +220.56 | ± 23.54 |
| `potbet` | 10,000 (20,000) | +338.33 | ± 80.53 |
| `equity` | 10,000 (20,000) | +136.74 | ± 39.19 |

Pooled against `small-v1`: about +9.6 ± 4.0. This is no different from the first snapshot,
as expected: it is only 7% more iterations, and matches can't resolve changes under about 3–4 bb/100.

Third snapshot (iteration 361,037,458,426, at `gs://$BUCKET/snapshots/medium1000-v1-3/`):

| Opponent | Deals (hands) | bb/100 | 95% CI |
|---|---|---|---|
| `small-v1`, seed 1 | 100,000 (200,000) | +12.65 | ± 5.75 |
| `small-v1`, seed 2 | 100,000 (200,000) | +8.13 | ± 5.65 |
| Second snapshot, seed 1 | 100,000 (200,000) | +0.30 | ± 2.42 |
| Second snapshot, seed 2 | 100,000 (200,000) | +0.55 | ± 2.56 |

- Pooled: about +10.4 ± 4.0 against `small-v1`, and about +0.4 ± 1.8 against the second snapshot.
- 33% more iterations gives no difference these matches can detect (under about 2 bb/100).
  Comparisons need checkpoints far apart, ideally the final one.
- Two `medium1000` bots in one match peak at 9.7 GB resident.

## Telegram notifications

`TELEGRAM_TOKEN` and `TELEGRAM_CHAT_ID` in `infra/config.env` turn on three senders (see `poker_agent/notify.py`):

- **`pk-watch`** sends a progress message when it starts, every 6 hours, and on `done`, `error` or `stopped-at-cap`.
  The message gives hours used out of the budget, the spend, and the last `[checkpoint]` line of `train.log`.
  - `pk-watch` has no public IP, so it reaches `api.telegram.org` through Cloud NAT (`pk-nat` on router `pk-router`, us-central1).
  - `pk-train` keeps its external IP and doesn't use the NAT.
- **`match.py --notify infra/config.env`** sends the result line when the match finishes.
- **Evaluations run on `pk-eval`** (`infra/create_eval_vm.sh`). It's an e2-highmem-2 spot VM with no public IP that stays stopped until there's work.
  - **What it evaluates:** on boot, `poker_agent.cloud_eval` evaluates every snapshot in `gs://$BUCKET/snapshots/` that has no `evals/<name>/results.txt` yet. Each snapshot plays `small-v1` (2 × 100,000 deals), the baselines, and the previous snapshot (2 × 100,000). Every result is pinged, then the VM powers off.
  - **Final checkpoint:** once the run is `DONE`, it copies the final checkpoint to `snapshots/$RUN-final`. That one also plays snapshot 1.
  - **Who starts it:** `pk-watch` (`EVAL_INSTANCE=pk-eval`), whenever something is pending. After `DONE`, the watcher keeps running until the final evaluation exists, so evaluations don't depend on the laptop.
  - **Failure limits:**
    - A snapshot that fails 3 boots gets `evals/<name>/FAILED`.
    - 3 failed boots in a row write `evals/_vm/FAILED`, which stops `pk-watch` from starting the VM.
    - Delete either marker to retry.
  - **Build:** `_pk` is built without `PK_NATIVE`, because an e2 VM can come back on another CPU platform after a stop.
  - **Assets:** it reads the `$ABS` and `small` abstractions, plus `gs://$BUCKET/blueprints/small-v1/checkpoint.bin`.
- **Slumbot runs (`/slumbot [name] [hands]`) also run on `pk-eval`** (`poker_agent/slumbot_eval.py`). There is one run at a time, as one sequential session; the default is 20,000 hands, about 20 hours at about 1,000 hands per hour.
  - **Chunks:** play happens in chunks of 400 hands. The first chunk is a 100-hand smoke test.
  - **Storage:** the hand log is kept on the VM's disk and in `gs://$BUCKET/slumbot/<name>/`.
  - **Snapshot evaluations come first:** they run between chunks.
  - **Errors:** connection errors pause the run and retry every 20 minutes, and never count as a failed boot. More than 2 engine or translation errors in one chunk stop it with `FAILED`.
  - **Changing the length:** rewrite `slumbot/<name>/target` to extend or shorten the run.
  - **Preemptions:** `pk-watch` restarts the VM while a run is unfinished.
- **The `pk-auto-eval` user service in WSL is now only the Telegram listener.**
  - It runs `python -m poker_agent.auto_eval --config infra/config.env`.
  - The Windows task "WSL keep-alive (poker_agent)" runs `wsl.exe -e sleep infinity` at logon, so WSL doesn't shut down while idle.
  - `systemctl --user` doesn't work from a non-interactive `wsl -e` shell, because WSLg mounts over `/run/user/1000`. Use a WSL terminal.

Redeploying the watcher onto new source, right after a checkpoint (there is no restart protection while it reboots):

```sh
infra/stage.sh                                   # needs a committed tree
gcloud storage cp infra/config.env gs://$BUCKET/watch/config.env
gcloud compute instances add-metadata pk-watch --zone=$ZONE --metadata=pk-src-sha=$(git rev-parse --short=12 HEAD)
gcloud compute instances reset pk-watch --zone=$ZONE
```

### Bot commands

The laptop listener (`auto_eval`) is the bot's only `getUpdates` listener: Telegram allows one per bot. It answers only `TELEGRAM_CHAT_ID`.
While `auto_eval` is down, commands get no reply; the 6-hourly pushes from `pk-watch` continue.

| Command | Effect |
|---|---|
| `/status` | Watcher-style progress, the `pk-eval` state, pending snapshots and the latest results |
| `/eval` | Server-side copy of the live checkpoint to `snapshots/$RUN-<n+1>`, then starts `pk-eval` |
| `/eval <name>` | Deletes `evals/<name>/` and starts `pk-eval` to re-run that snapshot |
| `/slumbot [name] [hands]` | Starts or extends a Slumbot run, by default on the latest snapshot for 20,000 hands |
| `/help` | Lists the commands |

On start, the listener skips pending messages, so a restart doesn't replay an old `/eval`.

## Local best response (LBR)

`python -m poker_agent.lbr` lower-bounds a bot's exploitability. It implements Algorithm 1 of Lisý & Bowling 2017, "Equilibrium Approximation Quality of Current No-Limit Poker Bots" (arXiv 1612.07547).

How it works:

- LBR tracks the bot's exact range over all 1,326 hole-card combos, using the bot's own action probabilities (`BlueprintPolicy.range_probs`).
- At each decision it takes the action with the best expected value. It assumes the hand is then checked down unless the bot folds right away. Showdown equity is computed exactly by `equity_vs_range`.
- Because LBR is a legal strategy, its win rate is a lower bound on what a best response would win.

Usage notes:

- The default variant is the paper's `fcpa`, rounds 3-4: fold, call, pot and all-in, with best responses on the turn and river only.
  - `--rounds 2-4` also best-responds on the flop. It is about 15× slower.
  - Preflop best response is not supported.
- Every deal is played twice, with seats swapped.

Validation:

- Against always-call, LBR wins +49.6 BB/hand (the paper reports 49.0 ± 0.4).
- Against small-v1 it wins +171 ± 71 bb/100 over 4,000 hands. Rounds 2-4 gives +219 ± 75.
- The paper reports Slumbot 2016 at 4020 ± 115 mbb/g (= 402 bb/100) under the same variant.

Speed: about 150 hands/s on the laptop for rounds 3-4.

Cloud runs: `infra/lbr_startup.sh` runs on a one-off spot VM, `pk-lbr`. The startup script reads two metadata keys:

- `pk-src-sha`
- `pk-lbr-targets`, in the form `"name:deals ..."`

Results go to `gs://$BUCKET/lbr/<name>/result.txt` and `log.txt`. Delete the VM when it is done:

    gcloud compute instances delete pk-lbr --zone=us-central1-a --project=rl-poker-project

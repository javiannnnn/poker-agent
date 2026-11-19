# GCP Blueprint Run Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Train the full blueprint (medium betting tree, 500 postflop buckets) on a 56-vCPU C2D spot VM for about 100 USD. Survive preemption, and stop at a hard budget line even if the local machine is off.

**Architecture:**
- **Local machine:** builds the card abstraction and stages it, plus a source tarball, to a GCS bucket.
- **On the VM:**
  - A startup script runs on every boot: it builds `pk_train` from the tarball, then starts a stdlib-only Python supervisor.
  - The supervisor runs `pk_train` for whatever is left of an hour budget kept on the persistent disk, and copies each new checkpoint to GCS.
  - When the budget is spent, the VM shuts itself down.
- **Preemption:** the VM is stopped, not deleted (`--instance-termination-action=STOP`). A local watcher restarts it. If the watcher isn't running, only wall-clock time is lost, never credits.

**Tech Stack:** Google Cloud CLI (`gcloud compute`, `gcloud storage`), bash, Python 3.12 stdlib (supervisor and watcher), the existing C++ `pk_train`, pytest.

**Spec:** `docs/PLAN.md` (§4 Phase 3, §5 Budget) and `docs/blueprint_small.md` (measurements and the recommendation this plan implements).

## Global Constraints

- **Region and machine:** us-central1 (zone `us-central1-a`, fall back to `-b`/`-c` on capacity errors), `c2d-highmem-56`, Spot. Spot price confirmed in the console at about **0.91/h** (2026-11-19). The cheaper `c2d-highcpu-56` or `c2d-standard-56` may be used if the console shows a lower spot price and Task 2's measured RSS fits with 30% headroom.
- **Budget (USD, total credits ≈ 190):**
  - calibration ≤ 5;
  - main run ≤ 100 (`MAX_HOURS=110` at 0.91/h);
  - disk, GCS and egress ≤ 10;
  - everything else is reserve, which is not spent on the first attempt.
- **Hard stop:**
  - VM side: the supervisor never starts `pk_train` once `used_hours >= MAX_HOURS`, then powers the VM off.
  - Backstop: billing budget alerts at 25/50/75/90% of 190 USD, set by the user in the console.
- **Dates:** infrastructure ready and calibration done by **2026-12-14**; main run started by **2026-12-20**; credits expire about **2027-01-19**.
- **User actions** (Claude never changes quota or billing):
  - confirm the project ID (`rl-poker-project`?);
  - request C2D vCPU quota ≥ 56 in us-central1 if `preflight.sh` shows less;
  - create the budget alerts;
  - run `gcloud auth login` (`! gcloud auth login`).
- **Security:**
  - The VM uses the default compute service account with the `storage-rw` scope only.
  - No keys on disk, no Slumbot credentials anywhere in `infra/`.
  - The bucket is private (uniform access, public access prevention on).
- **Data:**
  - Training outputs live in `gs://$BUCKET/runs/$RUN/` and are never committed.
  - The abstraction lives in `gs://$BUCKET/abstraction/$ABS/`.
- **Idempotence:** every boot reruns the startup script. Re-running must never reset the hour ledger, re-fetch the abstraction that is already present, or start from scratch when a checkpoint exists.

## Review Focus

1. **Preemption mid-checkpoint.** The 30 s notice arrives while `save_rotating` writes 2.8 GB. The persistent disk keeps `checkpoint.prev.bin`, `load_latest` falls back to it, and the ledger loses at most 60 s of accounting.
2. **Ledger after an unclean stop.** If the VM loses power, the ledger must not under-count. It is flushed every 60 s, and the supervisor rounds the lost tail up by adding one flush interval on start.
3. **Uploading a checkpoint that is being rotated.** `gcloud storage cp` opens the file once. A rename over the path leaves the open inode intact, so the upload is of one complete file, never a mix.
4. **Watcher restarting a finished run.** The supervisor writes a `DONE` marker to GCS when the budget is spent or the target is reached. The watcher must never start a VM whose run has `DONE`.
5. **Spot capacity errors on start.** `gcloud compute instances start` fails with a resource-availability error. The watcher logs it and retries next poll, and never deletes or recreates the instance, which would lose the disk.

---

### Task 1: `medium` betting preset

**Files:**
- Modify: `cpp/cfr/betting.cpp` (`BettingAbstraction::preset`)
- Test: `cpp/tests/betting_test.cpp`

**Interfaces:**
- Produces: `BettingAbstraction::preset("medium")`. Python `BlueprintBot` and `pk_train --betting medium` pick it up by name.

- [ ] **Step 1: Write the failing test** `Betting.MediumPresetShape`. Its values were measured with the scratch tree tool on 2026-11-19:
  - `BettingTree::build(preset("medium")).num_nodes() == 466130`;
  - decision-action totals per street (sum of `num_actions` over nodes with `player >= 0`): preflop 489, flop 7296, turn 65096, river 393248.
- [ ] **Step 2: Run it:** `ctest --preset wsl -R MediumPreset`. Expected: FAIL with "unknown betting preset: medium".
- [ ] **Step 3: Implement the preset.**
  - Preflop: `first_bet = {0.5, 1.0, 2.0}`, `raise = {0.75, 1.5}`, cap 4.
  - Flop, turn and river: `first_bet = {0.33, 0.66, 1.0, 1.5}`, `raise = {0.75, 1.5}`, cap 3.
  - `max_raises = {4, 3, 3, 3}`.
- [ ] **Step 4: Run the full suite:** `ctest --preset wsl && pytest -q`. Expected: all pass (106 C++ tests).
- [ ] **Step 5: Commit:** `feat(cfr): medium betting preset`.

### Task 2: Build `medium500` abstraction and measure locally

**Files:** Modify `docs/abstraction.md` (append a `medium500` section). No code.

**Interfaces:**
- Consumes: `pk_build_abstraction`, plus `pk_train` with `--betting medium`.
- Produces:
  - `~/.cache/poker_agent/abstraction/medium500/`, used by Tasks 5–7;
  - the measured `RATIO` (small-tree it/s ÷ medium-tree it/s, same thread count), used by Task 6's gate.

- [ ] **Step 1: Build the abstraction.**
  - Command: `pk_build_abstraction --name medium500 --k 169,500,500,500 --threads 14`.
  - Run it in the background, overnight, with `/usr/bin/time -v`.
  - Expected: exit 0, no empty buckets, `meta.json` k = 169,500,500,500.
  - The river step dominates: about 10× the 50-bucket build's 21 min of river time.
- [ ] **Step 2: Local throughput probe.**
  - Command: `pk_train --name probe-medium --abstraction …/medium500 --betting medium --threads 14 --minutes 5 --checkpoint-minutes 100 --out ~/.cache/poker_agent/blueprints/probe-medium`, under `/usr/bin/time -v`.
  - Expected: it prints `infoset-actions 232902641` (= 169×489 + 500×465640) and memory about 2.79 GB.
  - Record it/s, peak RSS and `RATIO` = 333000 / measured it/s.
  - Delete the probe output afterwards.
- [ ] **Step 3: Record and commit.** Record build time, peak RSS, bucket-size table and probe figures in `docs/abstraction.md`. Commit: `docs: medium500 abstraction build and medium-tree throughput`.
  - **Gate:** peak RSS of the probe × 1.3 must fit the chosen machine. Projected iterations per infoset-action must be ≥ 500, using `RATIO` in place of the assumed 3: `(333000 × 56/14 / RATIO) × 3600 × 110 / 232.9e6`.
  - If it falls below 500, rule in the ledger: train the `small` tree on `medium500` buckets instead (36.1M IA), which needs no rebuild.

### Task 3: VM supervisor `cloud_run`

**Files:**
- Create: `python/poker_agent/cloud_run.py`
- Test: `python/tests/test_cloud_run.py`

**Interfaces:**
- Produces:
  - `Ledger(path)` with `.used_seconds() -> float`, `.add(seconds)` (atomic tmp+rename JSON `{"used_seconds": …, "sessions": n}`) and `.start_session(flush_interval)`. When an earlier session exists, it adds `flush_interval` once to cover an unclean previous stop; the first session adds nothing.
  - `remaining_minutes(ledger, max_hours) -> float` (≥ 0).
  - `run(cfg, *, spawn, upload, clock, sleep) -> str`. It returns `"budget"`, `"done"` (pk_train finished its `--iterations` target) or `"signal"`. `cfg` is a `RunConfig` dataclass: `train_cmd: list[str]`, `out_dir`, `gcs_prefix`, `max_hours`, `flush_interval=60`, `poll=30`.
  - CLI: `python -m poker_agent.cloud_run --config /etc/pk/run.env`.
- Behaviour:
  - Start a session in the ledger.
  - If `remaining_minutes == 0`, upload `DONE` and return `"budget"`.
  - Otherwise spawn `train_cmd + ["--minutes", f"{remaining:.2f}", "--resume"]`. On the very first session there is no checkpoint, so pass `--resume` only if `out_dir/checkpoint.bin` or `checkpoint.prev.bin` exists.
  - Every `poll` s, if the `checkpoint.bin` mtime changed, `upload(local, f"{gcs_prefix}/checkpoint.bin")` and upload the ledger. Every `flush_interval` s, `ledger.add` the elapsed time.
  - Forward SIGTERM to the child and wait up to 25 s.
  - When the child exits: final ledger add and final upload. If `remaining_minutes` is now 0, upload `DONE` and return `"budget"`. Otherwise return `"signal"`.
  - The CLI powers off (`systemctl poweroff`) on `"budget"` or `"done"`.

- [ ] **Step 1: Write the failing tests.** Use a fake clock, a fake spawn returning a scripted fake process, and a list-recording fake upload. Each test name states its assertion:
  - `test_first_session_runs_without_resume_and_with_full_minutes`: max_hours 2, empty dir. The command ends `--minutes 120.00` and has no `--resume`.
  - `test_resume_passes_remaining_minutes`: the ledger already holds 1.5 h of 2. The command has `--minutes 29.00` (30 minutes left, minus the 1-minute allowance) and `--resume`.
  - `test_exhausted_budget_never_spawns_and_uploads_done`: spawn is never called, and the upload list has `DONE`.
  - `test_checkpoint_change_triggers_upload`: the fake process touches `checkpoint.bin` twice. There are exactly 2 checkpoint uploads plus the final one.
  - `test_ledger_flushes_every_interval_while_running`: on a first session, a 200 s run with interval 60 leaves the ledger at 200 s at exit, with ≥ 3 intermediate writes.
  - `test_sigterm_is_forwarded_and_returns_signal`.
  - `test_ledger_write_is_atomic`: a crash simulated between writing the tmp file and the rename leaves the old value readable.
- [ ] **Step 2: Run them:** `pytest python/tests/test_cloud_run.py -q`. Expected: FAIL (module missing).
- [ ] **Step 3: Implement `cloud_run.py`.** Stdlib only. The real `upload` shells out to `gcloud storage cp --quiet`.
- [ ] **Step 4: Run them:** `pytest -q`. Expected: all pass.
- [ ] **Step 5: Commit:** `feat(infra): VM training supervisor with hour ledger`.

### Task 4: Local watcher `cloud_watch`

**Files:**
- Create: `python/poker_agent/cloud_watch.py`
- Test: `python/tests/test_cloud_watch.py`

**Interfaces:**
- Consumes: the `DONE` marker and ledger JSON at `gs://$BUCKET/runs/$RUN/` (Task 3).
- Produces:
  - `poll_once(gc, cfg) -> str`, where `gc` is a `Gcloud` protocol with `status(instance, zone) -> str`, `start(instance, zone)` (raises `CapacityError`) and `cat(gcs_path) -> str | None`.
  - The function returns one of `"running"`, `"started"`, `"done"`, `"capacity-retry"`, `"stopped-at-cap"`.
  - CLI: `python -m poker_agent.cloud_watch --config infra/config.env [--every 120]`. It loops and prints one timestamped status line each poll, including the ledger's `used_hours / MAX_HOURS` and the cost so far (`used_hours × PRICE`).
- Behaviour:
  - `DONE` present → `"done"`; the watcher exits and never starts the VM.
  - Status `TERMINATED` or `STOPPED` (preempted) → start it → `"started"`.
  - Status `RUNNING` with ledger hours > `MAX_HOURS + 0.25` → `gcloud compute instances stop` → `"stopped-at-cap"`. This backstops a broken supervisor.

- [ ] **Step 1: Write the failing tests.** Use a fake `Gcloud`:
  - `test_done_marker_prevents_start`
  - `test_preempted_instance_is_started`
  - `test_capacity_error_is_retried_not_raised`
  - `test_over_cap_running_vm_is_stopped`
  - `test_running_under_cap_does_nothing`
  - `test_never_deletes`: the fake records every call, and none is a delete or create.
- [ ] **Step 2: Run them.** Expected: FAIL (module missing).
- [ ] **Step 3: Implement it.** The real `Gcloud` uses `subprocess.run(["gcloud", …], check=…)`. `CapacityError` is raised when stderr contains `ZONE_RESOURCE_POOL_EXHAUSTED` or `does not have enough resources`.
- [ ] **Step 4: Run them:** `pytest -q`. Expected: all pass.
- [ ] **Step 5: Commit:** `feat(infra): local preemption watcher`.

### Task 5: `infra/` scripts

**Files:**
- Create:
  - `infra/config.env.example`
  - `infra/preflight.sh`
  - `infra/stage.sh`
  - `infra/create_vm.sh`
  - `infra/startup.sh`
  - `infra/fetch_result.sh`
  - `infra/teardown.sh`
  - `infra/README.md`
- Test: `python/tests/test_infra_scripts.py`. It runs each script with `DRY_RUN=1` and a fake `gcloud` first on `PATH` that appends its argv to a log.
- Also add `infra/config.env` to `.gitignore`.

**Interfaces:**
- `config.env` keys: `PROJECT`, `ZONE`, `MACHINE`, `BUCKET`, `RUN`, `ABS`, `BETTING`, `MAX_HOURS`, `PRICE`, `THREADS`, `INSTANCE`, `DISK_GB=50`.
- `startup.sh` runs on the VM and is delivered as `startup-script` metadata, with config values in instance metadata `pk-*`. On each boot it:
  1. installs `build-essential cmake ninja-build python3-dev git` once (marker file `/var/lib/pk/deps`);
  2. downloads `src-<sha>.tar.gz` and rebuilds `pk_train` only when the sha changed;
  3. fetches the abstraction only when `meta.json` is missing;
  4. runs `cloud_run` as user `pk` under `systemd-run --unit pk-train`, so SIGTERM reaches it on shutdown.
- Each script:
  - `preflight.sh`: prints the project, region quotas for `C2D_CPUS` and `PREEMPTIBLE_CPUS`, the bucket's existence and the gcloud account. It exits non-zero if `C2D_CPUS` limit < 56.
  - `stage.sh`: `git archive HEAD` → `src-<sha>.tar.gz` → `gs://$BUCKET/src/`; uploads the abstraction dir if absent; records the sha in instance metadata on create.
  - `create_vm.sh` (summary): `gcloud compute instances create $INSTANCE --provisioning-model=SPOT --instance-termination-action=STOP --machine-type=$MACHINE --image-family=ubuntu-2404-lts-amd64 --image-project=ubuntu-os-cloud --boot-disk-size=${DISK_GB}GB --boot-disk-type=pd-balanced --scopes=storage-rw --metadata-from-file=startup-script=infra/startup.sh --metadata=pk-…`. It refuses if the instance already exists.
  - `fetch_result.sh`: downloads `checkpoint.bin`, `ledger.json` and the train log to `~/.cache/poker_agent/blueprints/$RUN/`.
  - `teardown.sh`: deletes the instance and its disk only after `fetch_result.sh` has succeeded (checks the local file size equals the GCS object size), with an interactive `yes` confirmation.

- [ ] **Step 1: Write the failing tests:**
  - `test_create_vm_uses_spot_stop_and_storage_scope`: the logged argv contains `--provisioning-model=SPOT`, `--instance-termination-action=STOP` and `--scopes=storage-rw`.
  - `test_create_vm_refuses_existing_instance`
  - `test_stage_uploads_tarball_named_by_sha`
  - `test_teardown_refuses_without_fetched_result`
  - `test_preflight_fails_on_low_c2d_quota`: the fake returns limit 24.
  - `test_all_scripts_pass_bash_n`
- [ ] **Step 2: Run them.** Expected: FAIL (scripts missing).
- [ ] **Step 3: Write the scripts** and the README, which gives the run order: preflight → stage → create → watch → fetch → teardown.
- [ ] **Step 4: Run them:** `pytest -q`. Expected: all pass.
- [ ] **Step 5: Commit:** `feat(infra): GCP spot VM scripts`.

### Task 5b: Training speedups (added 2026-11-19 at the user's request)

**Files:**
- Modify: `cpp/cfr/mccfr.{h,cpp}`, `cpp/tools/train.cpp`, `CMakeLists.txt`, `infra/startup.sh`, `infra/create_vm.sh`
- Test: `cpp/tests/mccfr_kuhn_test.cpp`, `python/tests/test_infra_scripts.py`

**What it adds:**
- **`PK_NATIVE` CMake option** (`-O3 -march=native`). Only the VM build turns it on.
- **Regret-based pruning:**
  - `MccfrConfig::{prune_after, prune_threshold, prune_prob}`.
  - It only skips non-terminal actions that regret matching plays with probability 0, so the node value stays exact.
- **Sampled average-strategy updates:**
  - `MccfrConfig::strategy_every`: updates on a random 1/k of iterations, weighted by k.
  - The choice is random, not by iteration number, which alternates players.
- **Defaults:** all off, and they draw no extra random numbers, so existing results stay bit-identical.
- **`pk_train` flags:** `--prune-after`, `--prune-threshold`, `--prune-prob`, `--strategy-every`. The VM gets them from `TRAIN_FLAGS` (metadata `pk-train-flags`).

**Tests:**
- Kuhn: a pruned action is not updated; nothing is pruned at probability 0; an action played with positive probability is never pruned; training still converges with pruning on.
- Sampled updates: they converge for both players at k = 2 and 10, and the total strategy mass stays within 3% (unbiased).
- Defaults unchanged.

**Acceptance (local A/B on the small tree, 14 threads, after the abstraction build finishes):**
- Two 30-minute runs from scratch: baseline vs. native build + chosen `TRAIN_FLAGS`.
- Record it/s for each.
- The tuned run must not lose to the baseline head-to-head: 200,000 hands, bb/100 ≥ 0 or a CI that includes 0.
- Pick `prune_after` and `prune_threshold` from that run.

### Task 6: Calibration run (≤ 5 USD, needs the user)

**Files:** Create `docs/gcp_run.md` (calibration section).

**Interfaces:**
- Consumes: everything above.
- Produces: the measured 56-vCPU it/s and the final `MAX_HOURS` for Task 7.

- [ ] **Step 1: Pre-flight.** The user confirms the project and authenticates. Run `preflight.sh`. Expected: quota ≥ 56, bucket OK.
- [ ] **Step 2: Start a calibration run.** `RUN=calib`, `MAX_HOURS=1`. Run `stage.sh`, `create_vm.sh`, then `cloud_watch` in the background.
  - Expected: within about 15 min, `ledger.json` and a first train log appear in GCS.
- [ ] **Step 3: Measure.**
  - it/s at 56 threads from the log.
  - Peak RSS from `/usr/bin/time` in the log (`startup.sh` wraps `pk_train`).
  - Restart once with `THREADS=28` in metadata for 10 min to check whether atomic contention limits scaling (deferred minor M3).
- [ ] **Step 4: Preemption drill.**
  - Run `gcloud compute instances stop $INSTANCE` mid-run; it sends the same ACPI shutdown as a preemption.
  - Expected: the log shows `[signal]` and a checkpoint, and the watcher restarts the VM.
  - The next log shows `resumed at iteration` equal to the signal checkpoint's.
  - The ledger only grows.
- [ ] **Step 5: Budget stop.** Expected: at 1 h the supervisor uploads `DONE` and the VM powers off by itself; the watcher prints `done` and exits.
- [ ] **Step 6: Record and commit.** Record the measurements and the calibration cost (from the Billing console) in `docs/gcp_run.md`. Commit: `docs: GCP calibration results`.
  - **Gate:** projected iterations per infoset-action ≥ 500 at `MAX_HOURS=110`. If it falls short, take Task 2's fallback (rule in the ledger).
  - If 28 threads gives > 60% of the 56-thread rate, note the contention.

### Task 7: Main run, retrieval and acceptance

**Files:** Modify `docs/gcp_run.md` (main run section) and `docs/PLAN.md` (tick Phase 3).

- [ ] **Step 1: Start the main run** with `RUN=medium500-v1` and `MAX_HOURS=110` (or the Task 6 value), by 2026-12-20. Run `cloud_watch` locally.
  - Expected: the cost line stays ≤ `MAX_HOURS × PRICE`.
  - Check in at least daily: `nonfinite 0` in the log, and the it/s steady.
- [ ] **Step 2: Fetch the result.** When the watcher prints `done`, run `fetch_result.sh`.
  - Expected: `checkpoint.bin` of about 2.8 GB locally, and its size matches GCS.
- [ ] **Step 3: Acceptance matches,** `PK_ABSTRACTION_DIR=…/medium500 PK_BETTING=medium`.
  - The new blueprint against `small-v1` (cross-abstraction, so `make_bot` needs a per-bot abstraction. If it doesn't support that, add `blueprint:<dir>@<abs>@<betting>` specs with a test first).
  - Plus `checkcall`, `potbet` and `equity`.
  - Expected: 200,000 hands against `small-v1` with bb/100 > 0 and the CI excluding 0; all baselines beaten.
- [ ] **Step 4: Tear down.** Run `teardown.sh`. Expected: no instances or disks left (`gcloud compute instances list`, `gcloud compute disks list` are empty). Keep the GCS checkpoint until the user says otherwise.
- [ ] **Step 5: Record and commit.** Record iterations, hours, total cost (from the Billing console) and the match table in `docs/gcp_run.md`. Commit: `docs: full blueprint GCP run results`.
  - **Gate:** if the new blueprint doesn't beat `small-v1`, use superpowers:systematic-debugging before any further spend. The reserve is for one re-run only.

# GCP blueprint run

These scripts train a blueprint on one spot VM.

How the run stays safe:
- **Self-limiting VM.** It enforces its own hour budget (`MAX_HOURS`), kept in a ledger on its
  disk and copied to GCS. When the budget is spent it powers itself off, even if your machine is off.
- **Stopped, never deleted.** Preemption stops the VM (`--instance-termination-action=STOP`);
  the disk and checkpoints stay.
- **Watcher.** `cloud_watch`, run locally, restarts the VM after each preemption. If the watcher
  isn't running, only wall-clock time is lost, never credits.

Run everything from the repo root in WSL, with the venv active and `gcloud` authenticated
(`gcloud auth login`).

## Run order

1. `cp infra/config.env.example infra/config.env`, then edit it:
   - the project ID and bucket name;
   - the spot `PRICE` from the console;
   - `RUN` and `MAX_HOURS`.
2. `bash infra/preflight.sh`. It checks the account, project, C2D quota and bucket; it is
   read-only and prints the bucket-create command if the bucket is missing.
3. `bash infra/stage.sh`. It uploads a tarball of `HEAD` (commit first) and the abstraction,
   if it isn't in GCS yet.
4. `bash infra/create_vm.sh`. It creates the spot VM. On boot, `startup.sh` builds `pk_train`
   and starts `cloud_run` as the systemd unit `pk-train`.
5. `python -m poker_agent.cloud_watch --config infra/config.env`. Leave it running; it prints
   hours used and the approximate cost every 2 minutes, and exits on `DONE` or `ERROR`.
6. `bash infra/fetch_result.sh`. It downloads `checkpoint.bin`, `ledger.json` and `train.log`
   to `~/.cache/poker_agent/blueprints/$RUN/` and checks the checkpoint size.
7. `bash infra/teardown.sh`. It deletes the VM and its disk, asking you to type `yes` first,
   and only after a successful fetch. GCS data is kept.

## Notes

- **Ledger vs. bill.** The ledger counts training time only. Boot and build add about 5 minutes
  on the first boot and about 1 minute per restart. The boot disk is billed while the VM is
  stopped.
- **Watching the VM:**
  - logs: `gcloud compute ssh $INSTANCE --zone=$ZONE -- sudo journalctl -u pk-train -f`;
  - peak memory: `systemctl show pk-train -p MemoryPeak`.
- **Preemption drill:** `gcloud compute instances stop $INSTANCE` sends the same shutdown
  signal as a preemption.
- **Starting a new run:** set a new `RUN`; the ledger and outputs are per run. To restart a
  finished run, delete `gs://$BUCKET/runs/$RUN/DONE`.
- **Budget alerts:** set them in Billing (25/50/75/90%) as a backstop. These scripts never
  change billing or quota.

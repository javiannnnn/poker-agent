#!/usr/bin/env bash
# Runs as root on every boot of the training VM. Idempotent: never resets the ledger or
# starts over when a checkpoint exists.
set -euo pipefail
md() { curl -fs -H Metadata-Flavor:Google "http://metadata.google.internal/computeMetadata/v1/instance/attributes/$1"; }
BUCKET="$(md pk-bucket)"; RUN="$(md pk-run)"; ABS="$(md pk-abs)"; BETTING="$(md pk-betting)"
THREADS="$(md pk-threads)"; MAX_HOURS="$(md pk-max-hours)"; SHA="$(md pk-src-sha)"
TRAIN_FLAGS="$(md pk-train-flags || true)"
STATE=/var/lib/pk
mkdir -p "$STATE" /etc/pk /data
# Reserve 1 GiB hugepages early on boot before apt/gcloud/cmake fragment memory.
if [ -w /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages ]; then
  MEM_GB="$(awk '/MemTotal:/ {printf "%d", $2/1048576}' /proc/meminfo 2>/dev/null || echo 0)"
  if [ "$MEM_GB" -ge 64 ]; then
    echo 26 > /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages 2>/dev/null || true
    GOT_HP="$(cat /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages 2>/dev/null || echo 0)"
    if [ "$GOT_HP" -lt 26 ] && [ -w /proc/sys/vm/compact_memory ]; then
      echo 1 > /proc/sys/vm/compact_memory 2>/dev/null || true
      echo 26 > /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages 2>/dev/null || true
    fi
  fi
fi
if [ ! -f "$STATE/deps" ]; then
  apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -yq build-essential cmake ninja-build python3-dev numactl
  command -v gcloud >/dev/null || snap install google-cloud-cli --classic
  touch "$STATE/deps"
fi
ABSD="/data/abstraction/$ABS"
if [ ! -f "$ABSD/meta.json" ]; then
  mkdir -p "$ABSD"
  gcloud storage cp -r "gs://$BUCKET/abstraction/$ABS/*" "$ABSD/"
fi
SRC="/opt/pk/src-$SHA"
if [ ! -x "$SRC/build/pk_train" ]; then
  rm -rf "$SRC" && mkdir -p "$SRC"
  gcloud storage cp "gs://$BUCKET/src/src-$SHA.tar.gz" /tmp/src.tar.gz
  tar -xzf /tmp/src.tar.gz -C "$SRC"
  # 2-pass PGO + LTO + -march=native build (~30 s steady-state pruned + discounted profile run).
  cmake -S "$SRC" -B "$SRC/build-pgo" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPK_NATIVE=ON -DPK_PGO_MODE=GENERATE -DPK_PGO_DIR="$SRC/pgo-data"
  cmake --build "$SRC/build-pgo" --target pk_train
  if [[ "$TRAIN_FLAGS" == *"--prune-pot-scales"* ]]; then
    PGO_FLAGS="--prune-after 500000 --prune-pot-scales 3000,1000,350,150 --strategy-every 8 --discount-every 500000 --discount-progressive --dcfr-alpha 1.5 --dcfr-beta 0.5 --strategy-weight-gamma 2.0 --strategy-weight-period 100000000"
  else
    PGO_FLAGS="--prune-after 500000 --prune-thresholds -1e7,-2e6,-5e5,-2e5 --strategy-every 8 --discount-every 500000 --discount-until 2000000 --strategy-weight-gamma 2.0 --strategy-weight-period 100000000"
  fi
  "$SRC/build-pgo/pk_train" --name pgo_probe --abstraction "$ABSD" --betting "$BETTING" --threads 4 --minutes 0.4 --checkpoint-minutes 999 --no-final-checkpoint --out /tmp/pgo_out $PGO_FLAGS || true
  rm -rf /tmp/pgo_out
  cmake -S "$SRC" -B "$SRC/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPK_NATIVE=ON -DPK_PGO_MODE=USE -DPK_PGO_DIR="$SRC/pgo-data"
  cmake --build "$SRC/build" --target pk_train
  rm -rf "$SRC/build-pgo" "$SRC/pgo-data"
fi
OUT="/data/runs/$RUN"
mkdir -p "$OUT"
if [ ! -f "$OUT/ledger.json" ]; then  # fresh disk: recover the run from GCS if it exists
  for f in ledger.json checkpoint.bin; do
    gcloud storage cp "gs://$BUCKET/runs/$RUN/$f" "$OUT/" 2>/dev/null || true
  done
fi
NUMA_PREFIX=""
command -v numactl >/dev/null && NUMA_PREFIX="numactl --interleave=all "
cat > /etc/pk/run.env <<EOV
TRAIN_CMD="${NUMA_PREFIX}$SRC/build/pk_train --name $RUN --abstraction $ABSD --betting $BETTING --threads $THREADS --checkpoint-minutes 15 --no-signal-checkpoint --out $OUT $TRAIN_FLAGS"
OUT_DIR=$OUT
GCS_PREFIX=gs://$BUCKET/runs/$RUN
MAX_HOURS=$MAX_HOURS
EOV
systemctl reset-failed pk-train 2>/dev/null || true
# KillMode=mixed: on shutdown/preemption only cloud_run gets SIGTERM; it forwards it to pk_train.
# Nice=10: 56 busy threads otherwise starve sshd (SSH banner timeouts in calibration).
systemd-run --unit pk-train -p KillMode=mixed -p TimeoutStopSec=28 -p Nice=10 --setenv=PYTHONPATH="$SRC/python" \
  python3 -m poker_agent.cloud_run --config /etc/pk/run.env

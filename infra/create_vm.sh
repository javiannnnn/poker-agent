#!/usr/bin/env bash
# Creates the spot training VM for HEAD's staged source. Refuses if the instance exists.
. "$(dirname "$0")/lib.sh"
sha="$(git rev-parse --short=12 HEAD)"
if g compute instances describe "$INSTANCE" --zone="$ZONE" >/dev/null 2>&1; then
  die "instance $INSTANCE already exists (start it, or run teardown.sh first)"
fi
g storage ls "gs://$BUCKET/src/src-$sha.tar.gz" >/dev/null 2>&1 || die "src-$sha not staged: run stage.sh"
g compute instances create "$INSTANCE" --zone="$ZONE" \
  --machine-type="$MACHINE" \
  --provisioning-model=SPOT --instance-termination-action=STOP \
  --image-family=ubuntu-2404-lts-amd64 --image-project=ubuntu-os-cloud \
  --boot-disk-size="${DISK_GB}GB" --boot-disk-type=pd-balanced \
  --scopes=storage-rw \
  --metadata-from-file="startup-script=$INFRA_DIR/startup.sh" \
  --metadata="^|^pk-bucket=$BUCKET|pk-run=$RUN|pk-abs=$ABS|pk-betting=$BETTING|pk-threads=$THREADS|pk-max-hours=$MAX_HOURS|pk-src-sha=$sha|pk-train-flags=${TRAIN_FLAGS:-}"
echo "created $INSTANCE; now run: python -m poker_agent.cloud_watch --config $CONFIG"

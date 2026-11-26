#!/usr/bin/env bash
# Creates the spot eval VM (default e2-custom-6-49152: 6 vCPUs / 48 GB RAM — fits two
# large2000 bots peaking near 42.5 GiB while staying under the 64-vCPU global quota with
# pk-train + pk-watch; matches are single-threaded). No public IP: it reaches GitHub, apt
# and Telegram through Cloud NAT.
# It starts at once and evaluates any pending snapshot, so seed evals/ for snapshots you
# don't want re-run first. Afterwards pk-watch starts it whenever there is work.
. "$(dirname "$0")/lib.sh"
EVAL_INSTANCE="${EVAL_INSTANCE:-pk-eval}"
EVAL_MACHINE="${EVAL_MACHINE:-e2-custom-6-49152}"
EVAL_DISK_GB="${EVAL_DISK_GB:-100}"
sha="$(git rev-parse --short=12 HEAD)"
if g compute instances describe "$EVAL_INSTANCE" --zone="$ZONE" >/dev/null 2>&1; then
  die "instance $EVAL_INSTANCE already exists (update pk-src-sha with add-metadata instead)"
fi
g storage ls "gs://$BUCKET/src/src-$sha.tar.gz" >/dev/null 2>&1 || die "src-$sha not staged: run stage.sh"
for p in abstraction/small/meta.json blueprints/small-v1/checkpoint.bin "abstraction/$ABS/meta.json"; do
  g storage ls "gs://$BUCKET/$p" >/dev/null 2>&1 || die "missing gs://$BUCKET/$p"
done
g storage cp "$CONFIG" "gs://$BUCKET/watch/config.env"
g compute instances create "$EVAL_INSTANCE" --zone="$ZONE" \
  --machine-type="$EVAL_MACHINE" --no-address \
  --provisioning-model=SPOT --instance-termination-action=STOP \
  --image-family=ubuntu-2404-lts-amd64 --image-project=ubuntu-os-cloud \
  --boot-disk-size="${EVAL_DISK_GB}GB" --boot-disk-type=pd-balanced \
  --scopes=storage-rw \
  --metadata-from-file="startup-script=$INFRA_DIR/eval_startup.sh" \
  --metadata="pk-bucket=$BUCKET,pk-src-sha=$sha"
echo "created $EVAL_INSTANCE; follow it with:"
echo "  gcloud compute instances get-serial-port-output $EVAL_INSTANCE --zone=$ZONE --project=$PROJECT | grep startup-script"

#!/usr/bin/env bash
# Creates the spot eval VM (e2-highmem-2: two medium1000 bots peak near 10 GB; matches are
# single-threaded). No public IP: it reaches GitHub, apt and Telegram through Cloud NAT.
# It starts at once and evaluates any pending snapshot, so seed evals/ for snapshots you
# don't want re-run first. Afterwards pk-watch starts it whenever there is work.
. "$(dirname "$0")/lib.sh"
EVAL_INSTANCE="${EVAL_INSTANCE:-pk-eval}"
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
  --machine-type=e2-highmem-2 --no-address \
  --provisioning-model=SPOT --instance-termination-action=STOP \
  --image-family=ubuntu-2404-lts-amd64 --image-project=ubuntu-os-cloud \
  --boot-disk-size=40GB --boot-disk-type=pd-balanced \
  --scopes=storage-rw \
  --metadata-from-file="startup-script=$INFRA_DIR/eval_startup.sh" \
  --metadata="pk-bucket=$BUCKET,pk-src-sha=$sha"
echo "created $EVAL_INSTANCE; follow it with:"
echo "  gcloud compute instances get-serial-port-output $EVAL_INSTANCE --zone=$ZONE --project=$PROJECT | grep startup-script"

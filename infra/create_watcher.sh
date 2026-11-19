#!/usr/bin/env bash
# Creates the always-on watcher VM (e2-micro, always-free tier, no public IP) that restarts the
# spot training VM after preemption. Its service account can only get/start/stop instances and
# read the bucket. Idempotent for the service account, role and bindings; refuses an existing VM.
. "$(dirname "$0")/lib.sh"
WATCH_INSTANCE="${WATCH_INSTANCE:-pk-watch}"
SA_NAME=pk-watcher
SA="$SA_NAME@$PROJECT.iam.gserviceaccount.com"
ROLE_ID=pkWatcher
sha="$(git rev-parse --short=12 HEAD)"
if g compute instances describe "$WATCH_INSTANCE" --zone="$ZONE" >/dev/null 2>&1; then
  die "instance $WATCH_INSTANCE already exists (run delete_watcher.sh first)"
fi
g storage ls "gs://$BUCKET/src/src-$sha.tar.gz" >/dev/null 2>&1 || die "src-$sha not staged: run stage.sh"

g iam service-accounts describe "$SA" >/dev/null 2>&1 ||
  g iam service-accounts create "$SA_NAME" --display-name="poker_agent spot watcher"
g iam roles describe "$ROLE_ID" >/dev/null 2>&1 ||
  g iam roles create "$ROLE_ID" --title="poker_agent watcher" \
    --permissions=compute.instances.get,compute.instances.start,compute.instances.stop --stage=GA
g projects add-iam-policy-binding "$PROJECT" --member="serviceAccount:$SA" \
  --role="projects/$PROJECT/roles/$ROLE_ID" --condition=None >/dev/null
g storage buckets add-iam-policy-binding "gs://$BUCKET" --member="serviceAccount:$SA" \
  --role=roles/storage.objectViewer >/dev/null
# No public IP: Google APIs are reached through Private Google Access.
g compute networks subnets update default --region="$REGION" --enable-private-ip-google-access
g storage cp "$CONFIG" "gs://$BUCKET/watch/config.env"

g compute instances create "$WATCH_INSTANCE" --zone="$ZONE" \
  --machine-type=e2-micro --no-address \
  --image-family=debian-12 --image-project=debian-cloud \
  --boot-disk-size=10GB --boot-disk-type=pd-standard \
  --service-account="$SA" --scopes=cloud-platform \
  --metadata-from-file="startup-script=$INFRA_DIR/watch_startup.sh" \
  --metadata="pk-bucket=$BUCKET,pk-src-sha=$sha"
echo "created $WATCH_INSTANCE; follow it with:"
echo "  gcloud compute instances get-serial-port-output $WATCH_INSTANCE --zone=$ZONE --project=$PROJECT | grep cloud_watch"

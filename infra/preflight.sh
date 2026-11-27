#!/usr/bin/env bash
# Checks account, project, regional quota and bucket before any spend. Read-only.
. "$(dirname "$0")/lib.sh"
echo "account: $(gcloud config get-value account 2>/dev/null)"
echo "project: $(g projects describe "$PROJECT" --format='value(projectId)')"
need="${MACHINE##*-}"
case "$MACHINE" in
  c2d-*)
    quotas="$(g compute regions describe "$REGION" --format=json)"
    read -r c2d preempt < <(python3 -c '
import json, sys
q = {x["metric"]: x for x in json.load(sys.stdin)["quotas"]}
lim = lambda m: int(q.get(m, {}).get("limit", 0)) - int(q.get(m, {}).get("usage", 0))
print(lim("C2D_CPUS"), lim("PREEMPTIBLE_CPUS"))' <<<"$quotas")
    echo "$REGION free quota: C2D_CPUS $c2d, PREEMPTIBLE_CPUS $preempt (need $need for $MACHINE)"
    [ "$c2d" -ge "$need" ] || die "C2D_CPUS quota $c2d < $need: request an increase in the console (IAM & Admin > Quotas)"
    ;;
  *)
    pinfo="$(g compute project-info describe --format=json)"
    cpus_all="$(python3 -c '
import json, sys
q = {x["metric"]: x for x in json.load(sys.stdin)["quotas"]}
print(int(q.get("CPUS_ALL_REGIONS", {}).get("limit", 0)) - int(q.get("CPUS_ALL_REGIONS", {}).get("usage", 0)))' <<<"$pinfo")"
    echo "free global quota: CPUS_ALL_REGIONS $cpus_all (need $need for $MACHINE)"
    [ "$cpus_all" -ge "$need" ] || die "CPUS_ALL_REGIONS quota $cpus_all < $need: request an increase in the console (IAM & Admin > Quotas)"
    ;;
esac
if g storage buckets describe "gs://$BUCKET" >/dev/null 2>&1; then
  echo "bucket gs://$BUCKET: ok"
else
  echo "bucket gs://$BUCKET missing; create it with:"
  echo "  gcloud storage buckets create gs://$BUCKET --project=$PROJECT --location=$REGION --uniform-bucket-level-access --public-access-prevention"
  exit 1
fi
echo "preflight ok"

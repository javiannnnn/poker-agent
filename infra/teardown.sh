#!/usr/bin/env bash
# Deletes the VM and its boot disk, only after fetch_result.sh succeeded. GCS data is kept.
. "$(dirname "$0")/lib.sh"
[ -f "$RESULTS_DIR/.fetched" ] || die "run fetch_result.sh first"
[ "$(cat "$RESULTS_DIR/.fetched")" = "$(stat -c %s "$RESULTS_DIR/checkpoint.bin")" ] || die "local checkpoint changed since fetch"
read -r -p "Delete $INSTANCE and its disk? Type yes: " answer
[ "$answer" = yes ] || die "aborted"
g compute instances delete "$INSTANCE" --zone="$ZONE" --delete-disks=all --quiet
echo "deleted $INSTANCE; gs://$BUCKET is kept"

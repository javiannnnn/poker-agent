#!/usr/bin/env bash
# Deletes the watcher VM and its disk. Leaves the training VM, bucket, service account and role.
. "$(dirname "$0")/lib.sh"
WATCH_INSTANCE="${WATCH_INSTANCE:-pk-watch}"
read -r -p "Delete $WATCH_INSTANCE and its disk? Type yes: " answer
[ "$answer" = yes ] || die "aborted"
g compute instances delete "$WATCH_INSTANCE" --zone="$ZONE" --delete-disks=all --quiet
echo "deleted $WATCH_INSTANCE"

#!/usr/bin/env bash
# Downloads the run's checkpoint, ledger and log; verifies the checkpoint size.
. "$(dirname "$0")/lib.sh"
mkdir -p "$RESULTS_DIR"
rm -f "$RESULTS_DIR/.fetched"
for f in ledger.json train.log checkpoint.bin; do g storage cp "$RUN_PREFIX/$f" "$RESULTS_DIR/$f"; done
remote="$(g storage objects describe "$RUN_PREFIX/checkpoint.bin" --format='value(size)')"
local_size="$(stat -c %s "$RESULTS_DIR/checkpoint.bin")"
[ "$remote" = "$local_size" ] || die "checkpoint size mismatch: GCS $remote, local $local_size"
echo "$remote" > "$RESULTS_DIR/.fetched"
echo "fetched $RUN to $RESULTS_DIR ($remote bytes)"

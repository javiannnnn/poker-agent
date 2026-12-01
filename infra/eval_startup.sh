#!/usr/bin/env bash
# Runs as root on every boot of the eval VM: builds _pk once per source sha, fetches assets,
# evaluates every pending snapshot (cloud_eval), then powers off. pk-watch starts it again
# when there is new work. After 3 failed boots in a row it writes evals/_vm/FAILED, which
# stops pk-watch from starting it (delete that object to re-enable).
set -uo pipefail
md() { curl -fs -H Metadata-Flavor:Google "http://metadata.google.internal/computeMetadata/v1/instance/attributes/$1"; }
tg() { ( . /etc/pke.env && curl -s --max-time 15 --data-urlencode "chat_id=$TELEGRAM_CHAT_ID" \
  --data-urlencode "text=$1" "https://api.telegram.org/bot$TELEGRAM_TOKEN/sendMessage" >/dev/null ) 2>/dev/null || true; }
BUCKET="$(md pk-bucket)"; SHA="$(md pk-src-sha)"
STATE=/var/lib/pke
mkdir -p "$STATE" /data
FAILS="$(cat "$STATE/fails" 2>/dev/null || echo 0)"

finish() {
  local code=$?
  if [ "$code" -ne 0 ]; then
    FAILS=$((FAILS + 1)); echo "$FAILS" > "$STATE/fails"
    tg "[eval] eval VM boot failed (exit $code, $FAILS in a row); see its serial console"
    if [ "$FAILS" -ge 3 ]; then
      echo "$FAILS failed boots" | gcloud storage cp - "gs://$BUCKET/evals/_vm/FAILED"
      tg "[eval] giving up: pk-watch won't start the eval VM until gs://$BUCKET/evals/_vm/FAILED is deleted"
    fi
  else
    echo 0 > "$STATE/fails"
  fi
  poweroff
}
trap finish EXIT
set -e

command -v gcloud >/dev/null || snap install google-cloud-cli --classic
gcloud storage cp "gs://$BUCKET/watch/config.env" /etc/pke.env
. /etc/pke.env
if [ ! -f "$STATE/deps" ]; then
  apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -yq build-essential cmake ninja-build python3-dev
  touch "$STATE/deps"
fi
python3 -c "import requests" 2>/dev/null || DEBIAN_FRONTEND=noninteractive apt-get install -yq python3-requests
SRC="/opt/pke/src-$SHA"
if ! ls "$SRC"/python/poker_agent/_pk*.so >/dev/null 2>&1; then
  rm -rf "$SRC" && mkdir -p "$SRC"
  gcloud storage cp "gs://$BUCKET/src/src-$SHA.tar.gz" /tmp/src.tar.gz
  tar -xzf /tmp/src.tar.gz -C "$SRC"
  # Use portable AVX2+FMA+LTO instead of -march=native: an e2 VM can switch CPU platforms across stop/start.
  cmake -S "$SRC" -B "$SRC/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPK_AVX2=ON
  cmake --build "$SRC/build" --target _pk
fi
for a in "$ABS" small; do
  if [ ! -f "/data/abstraction/$a/meta.json" ]; then
    mkdir -p "/data/abstraction/$a"
    gcloud storage cp -r "gs://$BUCKET/abstraction/$a/*" "/data/abstraction/$a/"
  fi
done
if [ ! -f /data/blueprints/small-v1/checkpoint.bin ]; then
  mkdir -p /data/blueprints/small-v1
  gcloud storage cp "gs://$BUCKET/blueprints/small-v1/checkpoint.bin" /data/blueprints/small-v1/
fi
PYTHONPATH="$SRC/python" python3 -u -m poker_agent.cloud_eval --config /etc/pke.env --data /data

#!/usr/bin/env bash
# One-off LBR VM: builds _pk at pk-src-sha, runs poker_agent.lbr against each snapshot in
# metadata pk-lbr-targets ("name:deals[:rounds[:bot]] ...", rounds like 4-4 (default 3-4),
# bot blueprint (default) or search; small-v1 uses the small abstraction), writes
# gs://$BUCKET/lbr/<name>[-r<rounds>][-search]/result.txt (skipping names that have one), pings Telegram, powers off.
set -uo pipefail
md() { curl -fs -H Metadata-Flavor:Google "http://metadata.google.internal/computeMetadata/v1/instance/attributes/$1"; }
tg() { ( . /etc/pke.env && curl -s --max-time 15 --data-urlencode "chat_id=$TELEGRAM_CHAT_ID" \
  --data-urlencode "text=$1" "https://api.telegram.org/bot$TELEGRAM_TOKEN/sendMessage" >/dev/null ) 2>/dev/null || true; }
trap 'tg "[lbr] VM job ended (exit $?)"; poweroff' EXIT
set -e
BUCKET="$(md pk-bucket)"; SHA="$(md pk-src-sha)"; TARGETS="$(md pk-lbr-targets)"
command -v gcloud >/dev/null || snap install google-cloud-cli --classic
gcloud storage cp "gs://$BUCKET/watch/config.env" /etc/pke.env
. /etc/pke.env
if [ ! -f /var/lib/pkl-deps ]; then
  apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -yq build-essential cmake ninja-build python3-dev
  touch /var/lib/pkl-deps
fi
SRC="/opt/pkl/src-$SHA"
if ! ls "$SRC"/python/poker_agent/_pk*.so >/dev/null 2>&1; then
  rm -rf "$SRC" && mkdir -p "$SRC"
  gcloud storage cp "gs://$BUCKET/src/src-$SHA.tar.gz" /tmp/src.tar.gz
  tar -xzf /tmp/src.tar.gz -C "$SRC"
  cmake -S "$SRC" -B "$SRC/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "$SRC/build" --target _pk
fi
for a in "$ABS" small; do
  if [ ! -f "/data/abstraction/$a/meta.json" ]; then
    mkdir -p "/data/abstraction/$a"
    gcloud storage cp -r "gs://$BUCKET/abstraction/$a/*" "/data/abstraction/$a/"
  fi
done
for t in $TARGETS; do
  IFS=: read -r name deals rounds bot <<<"$t"
  bot="${bot:-blueprint}"
  out="$name${rounds:+-r$rounds}"; rounds="${rounds:-3-4}"
  [ "$bot" = blueprint ] || out="$out-$bot"
  gcloud storage ls "gs://$BUCKET/lbr/$out/result.txt" >/dev/null 2>&1 && continue
  if [ "$name" = small-v1 ]; then src="blueprints/small-v1"; abs=small; betting=small
  else src="snapshots/$name"; abs="$ABS"; betting="$BETTING"; fi
  rm -rf /data/bp && mkdir -p /data/bp
  gcloud storage cp "gs://$BUCKET/$src/checkpoint.bin" /data/bp/
  tg "[lbr] $out: starting, $deals deals, rounds $rounds"
  log="/data/lbr-$out.log"
  OMP_NUM_THREADS=1 PYTHONPATH="$SRC/python" python3 -u -m poker_agent.lbr --bot "$bot:/data/bp@/data/abstraction/$abs@$betting" \
    --deals "$deals" --rounds "$rounds" --seed 1 --workers "$(nproc)" --progress-every 2500 2>&1 | sed "s#$bot:/data/bp@/data/abstraction/##" | tee "$log"
  gcloud storage cp "$log" "gs://$BUCKET/lbr/$out/log.txt"
  tail -1 "$log" | sed "s#^#$out: #" | gcloud storage cp - "gs://$BUCKET/lbr/$out/result.txt"
  tg "[lbr] $out finished: $(tail -1 "$log")"
done

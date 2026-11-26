#!/usr/bin/env bash
# Runs as root on every boot of the watcher VM: fetches the code and config from the bucket
# and runs cloud_watch + auto_eval (Telegram command listener) as systemd units.
set -euo pipefail
md() { curl -fs -H Metadata-Flavor:Google "http://metadata.google.internal/computeMetadata/v1/instance/attributes/$1"; }
BUCKET="$(md pk-bucket)"; SHA="$(md pk-src-sha)"
SRC="/opt/pkw/src-$SHA"
if [ ! -d "$SRC/python" ]; then
  rm -rf "$SRC" && mkdir -p "$SRC"
  gcloud storage cp "gs://$BUCKET/src/src-$SHA.tar.gz" /tmp/src.tar.gz
  tar -xzf /tmp/src.tar.gz -C "$SRC"
fi
gcloud storage cp "gs://$BUCKET/watch/config.env" /etc/pkw.env
systemctl reset-failed pk-watch pk-bot 2>/dev/null || true
systemd-run --unit pk-watch -p Restart=on-failure -p RestartSec=60 \
  -p StandardOutput=journal+console -p StandardError=journal+console \
  --setenv=PYTHONPATH="$SRC/python" python3 -u -m poker_agent.cloud_watch --config /etc/pkw.env --every 120
systemd-run --unit pk-bot -p Restart=on-failure -p RestartSec=30 \
  -p StandardOutput=journal+console -p StandardError=journal+console \
  --setenv=PYTHONPATH="$SRC/python" python3 -u -m poker_agent.auto_eval --config /etc/pkw.env

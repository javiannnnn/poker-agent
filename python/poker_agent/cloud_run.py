"""VM-side training supervisor (stdlib only).

Runs pk_train for whatever is left of an hour budget kept in OUT_DIR/ledger.json, copies
each new checkpoint to GCS, and powers the VM off when the budget is spent. Every boot
runs it again, so the budget holds across preemptions.

Usage: python -m poker_agent.cloud_run --config /etc/pk/run.env
"""
from __future__ import annotations

import argparse
import json
import os
import shlex
import signal
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path

EXHAUSTED_MINUTES = 0.5  # below this, starting pk_train is not worth it


@dataclass
class RunConfig:
    train_cmd: list[str]
    out_dir: Path
    gcs_prefix: str
    max_hours: float
    flush_interval: float = 60
    poll: float = 30


def read_env(path: str | os.PathLike) -> dict[str, str]:
    """KEY=VALUE lines (shell-style quotes, # comments)."""
    env = {}
    for line in Path(path).read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        env[k.strip()] = " ".join(shlex.split(v))  # strips quotes
    return env


def load_config(path: str | os.PathLike) -> RunConfig:
    env = read_env(path)
    return RunConfig(train_cmd=shlex.split(env["TRAIN_CMD"]), out_dir=Path(env["OUT_DIR"]),
                     gcs_prefix=env["GCS_PREFIX"], max_hours=float(env["MAX_HOURS"]))


class Ledger:
    """Hours this run has used, persisted with an atomic tmp+rename."""

    def __init__(self, path: Path):
        self.path = Path(path)
        try:
            self._data = json.loads(self.path.read_text())
        except FileNotFoundError:
            self._data = {"used_seconds": 0.0, "sessions": 0}

    def used_seconds(self) -> float:
        return float(self._data["used_seconds"])

    def sessions(self) -> int:
        return int(self._data["sessions"])

    def _write(self, data: dict) -> None:
        tmp = self.path.with_suffix(".tmp")
        tmp.write_text(json.dumps(data))
        os.replace(tmp, self.path)
        self._data = data

    def add(self, seconds: float) -> None:
        self._write({**self._data, "used_seconds": self.used_seconds() + seconds})

    def start_session(self, flush_interval: float) -> None:
        # A previous session may have stopped up to one flush interval after its last write.
        extra = flush_interval if self.sessions() > 0 else 0.0
        self._write({"used_seconds": self.used_seconds() + extra, "sessions": self.sessions() + 1})


def remaining_minutes(ledger: Ledger, max_hours: float) -> float:
    return max(0.0, max_hours * 60 - ledger.used_seconds() / 60)


def run(cfg: RunConfig, *, spawn, upload, clock=time.monotonic, sleep=time.sleep,
        stop_requested=lambda: False) -> str:
    """Returns "budget", "done", "error" or "signal"."""
    out = Path(cfg.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    ledger = Ledger(out / "ledger.json")
    ledger.start_session(cfg.flush_interval)
    ckpt, log = out / "checkpoint.bin", out / "train.log"

    def put(local: Path) -> None:
        if local.exists():
            upload(local, f"{cfg.gcs_prefix}/{local.name}")

    def marker(name: str) -> None:
        (out / name).write_text(f"{ledger.used_seconds() / 3600:.3f} hours\n")
        put(out / name)

    left = remaining_minutes(ledger, cfg.max_hours)
    if left < EXHAUSTED_MINUTES:
        put(ledger.path)
        marker("DONE")
        return "budget"

    cmd = list(cfg.train_cmd) + ["--minutes", f"{left:.2f}"]
    if ckpt.exists() or (out / "checkpoint.prev.bin").exists():
        cmd.append("--resume")
    mtime = lambda: ckpt.stat().st_mtime_ns if ckpt.exists() else None  # noqa: E731
    seen = mtime()
    proc = spawn(cmd, log)
    last_flush = clock()
    signalled = False
    bg_upload: threading.Thread | None = None

    def start_bg_ckpt_upload() -> None:
        nonlocal bg_upload
        if bg_upload is not None and bg_upload.is_alive():
            return  # skip overlapping periodic upload; next tick or final upload catches up
        bg_upload = threading.Thread(target=lambda: (put(ckpt), put(log)), daemon=True)
        bg_upload.start()

    while True:
        code = proc.poll()
        if code is not None:
            break
        if stop_requested():
            proc.send_signal(signal.SIGTERM)
            try:
                code = proc.wait(timeout=25)
            except subprocess.TimeoutExpired:
                proc.kill()
                code = proc.wait()
            signalled = True
            break
        sleep(cfg.poll)
        if clock() - last_flush >= cfg.flush_interval:
            now = clock()
            ledger.add(now - last_flush)
            last_flush = now
            put(ledger.path)
        if mtime() != seen:
            seen = mtime()
            start_bg_ckpt_upload()

    if bg_upload is not None and bg_upload.is_alive() and not signalled:
        bg_upload.join()
    ledger.add(clock() - last_flush)
    if signalled:
        for f in (ledger.path, log):
            put(f)
        if mtime() != seen:
            put(ckpt)
        return "signal"
    for f in (ckpt, log, ledger.path):
        put(f)
    if code != 0:
        marker("ERROR")
        return "error"
    if remaining_minutes(ledger, cfg.max_hours) < EXHAUSTED_MINUTES:
        marker("DONE")
        return "budget"
    marker("DONE")  # pk_train reached its own target early
    return "done"


def gcloud_upload(local: Path, remote: str) -> None:
    subprocess.run(["gcloud", "storage", "cp", "--quiet", str(local), remote], check=False)


def popen_spawn(cmd: list[str], log_path: Path):
    log = open(log_path, "ab")
    return subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--no-poweroff", action="store_true")
    args = p.parse_args()
    cfg = load_config(args.config)
    stop_event = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: stop_event.set())
    result = run(
        cfg,
        spawn=popen_spawn,
        upload=gcloud_upload,
        sleep=stop_event.wait,
        stop_requested=stop_event.is_set,
    )
    print(f"cloud_run: {result}", flush=True)
    if result in ("budget", "done", "error") and not args.no_poweroff:
        subprocess.run(["systemctl", "poweroff"], check=False)


if __name__ == "__main__":
    main()

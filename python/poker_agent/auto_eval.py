"""Laptop (WSL) job: evaluates each new snapshot in gs://$BUCKET/snapshots/ and pings Telegram.

Every --every seconds it lists the snapshot prefixes. Each one not yet in the state file is
downloaded and played, one match at a time (two medium1000 bots peak near 10 GB), against
small-v1, the baselines and the previously evaluated snapshot. When the run is DONE, its final
checkpoint is copied to snapshots/<RUN>-final and evaluated the same way.

On first start, snapshots that already exist are recorded as evaluated (--include-existing
evaluates them instead).

Usage: python -m poker_agent.auto_eval --config infra/config.env [--every 900]
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

from poker_agent.cloud_run import read_env
from poker_agent.notify import Telegram

CACHE = Path.home() / ".cache/poker_agent"
SMALL_V1 = f"blueprint:{CACHE}/blueprints/small-v1@{CACHE}/abstraction/small@small"


@dataclass(frozen=True)
class Match:
    b: str
    deals: int
    seed: int


def battery(prev_spec: str | None) -> list[Match]:
    ms = [Match(SMALL_V1, 100_000, 1), Match(SMALL_V1, 100_000, 2),
          Match("checkcall", 10_000, 1), Match("potbet", 10_000, 1), Match("equity", 10_000, 1)]
    if prev_spec:
        ms += [Match(prev_spec, 100_000, 1), Match(prev_spec, 100_000, 2)]
    return ms


def snapshot_names(ls_output: str, bucket: str) -> list[str]:
    """Snapshot prefix names from `gcloud storage ls gs://<bucket>/snapshots/`, sorted."""
    head = f"gs://{bucket}/snapshots/"
    return sorted(line[len(head):].strip("/") for line in ls_output.split()
                  if line.startswith(head) and line.endswith("/") and line != head)


class State:
    def __init__(self, path: Path):
        self.path = path
        self.evaluated: list[str] = json.loads(path.read_text())["evaluated"] if path.exists() else []

    def add(self, name: str) -> None:
        self.evaluated.append(name)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps({"evaluated": self.evaluated}, indent=1))


class Job:
    def __init__(self, config: str):
        self.config = config
        e = read_env(config)
        self.project, self.bucket, self.run = e["PROJECT"], e["BUCKET"], e["RUN"]
        self.abs_dir, self.betting = CACHE / "abstraction" / e["ABS"], e["BETTING"]
        self.tg = Telegram.from_config(config)

    def g(self, *args: str, check: bool = True) -> subprocess.CompletedProcess:
        return subprocess.run(["gcloud", *args, f"--project={self.project}"], capture_output=True,
                              text=True, check=check)

    def spec(self, name: str) -> str:
        return f"blueprint:{CACHE}/blueprints/{name}@{self.abs_dir}@{self.betting}"

    def list_snapshots(self) -> list[str]:
        r = self.g("storage", "ls", f"gs://{self.bucket}/snapshots/", check=False)
        return snapshot_names(r.stdout, self.bucket) if r.returncode == 0 else []

    def snapshot_final_if_done(self) -> None:
        run_prefix = f"gs://{self.bucket}/runs/{self.run}"
        final = f"gs://{self.bucket}/snapshots/{self.run}-final/checkpoint.bin"
        if self.g("storage", "ls", f"{run_prefix}/DONE", check=False).returncode != 0:
            return
        if self.g("storage", "ls", final, check=False).returncode == 0:
            return
        self.g("storage", "cp", f"{run_prefix}/checkpoint.bin", final)

    def download(self, name: str) -> None:
        dest = CACHE / "blueprints" / name
        if not (dest / "checkpoint.bin").exists():
            dest.mkdir(parents=True, exist_ok=True)
            self.g("storage", "cp", f"gs://{self.bucket}/snapshots/{name}/checkpoint.bin",
                   str(dest / "checkpoint.bin"))

    def evaluate(self, name: str, prev: str | None, log_dir: Path) -> None:
        self.tg.send(f"[eval] {name}: downloading and starting matches")
        self.download(name)
        if prev:
            self.download(prev)
        lines = []
        log = log_dir / f"auto_eval_{name}.log"
        for m in battery(self.spec(prev) if prev else None):
            cmd = [sys.executable, "-m", "poker_agent.match", "--a", self.spec(name), "--b", m.b,
                   "--deals", str(m.deals), "--seed", str(m.seed)]
            r = subprocess.run(cmd, capture_output=True, text=True)
            out = r.stdout.strip().splitlines()
            result = out[-1] if r.returncode == 0 and out else f"FAILED ({r.returncode}): {r.stderr[-300:]}"
            short = result.replace(f"{CACHE}/blueprints/", "").replace(f"{CACHE}/abstraction/", "")
            with log.open("a") as f:
                f.write(f"seed {m.seed}: {result}\n")
            lines.append(f"seed {m.seed}: {short}")
            self.tg.send(f"[eval] {name}\nseed {m.seed}: {short}")
        self.tg.send(f"[eval] {name} finished\n" + "\n".join(lines))


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--every", type=float, default=900)
    p.add_argument("--state", type=Path, default=CACHE / "auto_eval_state.json")
    p.add_argument("--log-dir", type=Path, default=Path("logs"))
    p.add_argument("--include-existing", action="store_true")
    args = p.parse_args()
    job, state = Job(args.config), State(args.state)
    args.log_dir.mkdir(parents=True, exist_ok=True)
    if not args.state.exists() and not args.include_existing:
        for name in job.list_snapshots():
            state.add(name)
    job.tg.send(f"[eval] watching gs://{job.bucket}/snapshots/ ({len(state.evaluated)} already evaluated)")
    while True:
        job.snapshot_final_if_done()
        for name in job.list_snapshots():
            if name not in state.evaluated:
                try:
                    job.evaluate(name, state.evaluated[-1] if state.evaluated else None, args.log_dir)
                except subprocess.CalledProcessError as e:  # gcloud failed: retry next poll
                    job.tg.send(f"[eval] {name}: gcloud failed, will retry: {(e.stderr or '')[-200:]}")
                    continue
                state.add(name)
        print(f"{time.strftime('%Y-%m-%d %H:%M:%S')} evaluated {len(state.evaluated)}", flush=True)
        time.sleep(args.every)


if __name__ == "__main__":
    main()

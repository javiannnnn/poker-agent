"""Laptop (WSL) job: evaluates each new snapshot in gs://$BUCKET/snapshots/ and pings Telegram.

Every --every seconds it lists the snapshot prefixes. Each one not yet in the state file is
downloaded and played, one match at a time (two medium1000 bots peak near 10 GB), against
small-v1, the baselines and the previously evaluated snapshot. When the run is DONE, its final
checkpoint is copied to snapshots/<RUN>-final and evaluated the same way.

On first start, snapshots that already exist are recorded as evaluated (--include-existing
evaluates them instead).

It also answers Telegram commands from the owner's chat (see tg_commands): /status, /eval
(snapshot the live checkpoint now and evaluate it), /eval <name> (re-run a snapshot).

Usage: python -m poker_agent.auto_eval --config infra/config.env [--every 900]
"""
from __future__ import annotations

import argparse
import json
import queue
import re
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path

from poker_agent import cloud_watch
from poker_agent.cloud_run import read_env
from poker_agent.notify import Telegram
from poker_agent.tg_commands import Commands, listen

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


def next_snapshot_name(run: str, names: list[str]) -> str:
    """<run>-<n+1>, where the bare <run> snapshot counts as 1."""
    pat = re.compile(rf"^{re.escape(run)}(?:-(\d+))?$")
    nums = [int(m.group(1) or 1) for m in map(pat.match, names) if m]
    return f"{run}-{max(nums, default=0) + 1}"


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
        self.current: str | None = None  # "name: match i/n" while evaluating
        self.requests: queue.Queue[str] = queue.Queue()
        self.wake = threading.Event()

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

    def snapshot_now(self) -> str:
        """Server-side copy of the live checkpoint (a direct download can stall mid-overwrite)."""
        name = next_snapshot_name(self.run, self.list_snapshots())
        self.g("storage", "cp", f"gs://{self.bucket}/runs/{self.run}/checkpoint.bin",
               f"gs://{self.bucket}/snapshots/{name}/checkpoint.bin")
        return name

    def request(self, name: str | None) -> str:
        """Called from the listener thread: queue an evaluation (None = snapshot the live run now)."""
        if name is None:
            name = self.snapshot_now()  # the main loop picks it up as a new snapshot
            msg = f"created snapshot {name}; evaluating it next"
        else:
            self.requests.put(name)
            msg = f"queued re-run of {name}"
        self.wake.set()
        return msg + (f" (busy with {self.current}, it starts after that)" if self.current else "")

    def status(self, state: State) -> str:
        cfg = cloud_watch.load_config(self.config)
        lines = [cloud_watch.progress_message(cloud_watch.Gcloud(cfg.project), cfg, "status"),
                 f"eval: {self.current or 'idle'}",
                 f"last evaluated: {state.evaluated[-1] if state.evaluated else 'none'}"]
        if self.requests.qsize():
            lines.append(f"queued re-runs: {self.requests.qsize()}")
        return "\n".join(lines)

    def download(self, name: str) -> None:
        dest = CACHE / "blueprints" / name
        if not (dest / "checkpoint.bin").exists():
            dest.mkdir(parents=True, exist_ok=True)
            self.g("storage", "cp", f"gs://{self.bucket}/snapshots/{name}/checkpoint.bin",
                   str(dest / "checkpoint.bin"))

    def evaluate(self, name: str, prev: str | None, log_dir: Path) -> None:
        self.current = f"{name}: downloading"
        self.tg.send(f"[eval] {name}: downloading and starting matches")
        self.download(name)
        if prev:
            self.download(prev)
        lines = []
        log = log_dir / f"auto_eval_{name}.log"
        matches = battery(self.spec(prev) if prev else None)
        for i, m in enumerate(matches, 1):
            self.current = f"{name}: match {i}/{len(matches)}"
            cmd = [sys.executable, "-m", "poker_agent.match", "--a", self.spec(name), "--b", m.b,
                   "--deals", str(m.deals), "--seed", str(m.seed)]
            r = subprocess.run(cmd, capture_output=True, text=True)
            out = r.stdout.strip().splitlines()
            result = out[-1] if r.returncode == 0 and out else f"FAILED ({r.returncode}): {r.stderr[-300:]}"
            short = result.replace(f"{CACHE}/blueprints/", "").replace(f"{CACHE}/abstraction/", "")
            with log.open("a") as f:
                f.write(f"seed {m.seed}: {result}\n")
            lines.append(f"seed {m.seed}: {short}")
            self.tg.send(f"[eval] {name} ({i}/{len(matches)})\nseed {m.seed}: {short}")
        self.tg.send(f"[eval] {name} finished\n" + "\n".join(lines))

    def run_one(self, name: str, prev: str | None, state: State, log_dir: Path) -> None:
        try:
            self.evaluate(name, prev, log_dir)
        except subprocess.CalledProcessError as e:  # gcloud failed: retry next poll
            self.tg.send(f"[eval] {name}: gcloud failed, will retry: {(e.stderr or '')[-200:]}")
            return
        finally:
            self.current = None
        if name not in state.evaluated:
            state.add(name)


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
    if job.tg.enabled:
        cmds = Commands(job.tg.chat_id, lambda: job.status(state), job.request, job.list_snapshots)
        threading.Thread(target=listen, args=(job.tg, cmds), daemon=True).start()
    job.tg.send(f"[eval] watching gs://{job.bucket}/snapshots/ ({len(state.evaluated)} already "
                "evaluated). Commands: /status /eval /help")
    while True:
        job.wake.clear()
        while not job.requests.empty():
            name = job.requests.get()
            earlier = [n for n in state.evaluated if n != name]
            job.run_one(name, earlier[-1] if earlier else None, state, args.log_dir)
        job.snapshot_final_if_done()
        for name in job.list_snapshots():
            if name not in state.evaluated:
                job.run_one(name, state.evaluated[-1] if state.evaluated else None, state, args.log_dir)
        print(f"{time.strftime('%Y-%m-%d %H:%M:%S')} evaluated {len(state.evaluated)}", flush=True)
        job.wake.wait(args.every)


if __name__ == "__main__":
    main()

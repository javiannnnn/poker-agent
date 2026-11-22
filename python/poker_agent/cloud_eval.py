"""Eval-VM job: evaluates every snapshot without results, then returns (the VM powers off).

pk-watch starts the stopped eval VM when there is work (a pending snapshot, or a DONE run
without a final evaluation). Each boot runs this once. A snapshot that has failed
MAX_ATTEMPTS boots gets a FAILED marker and is skipped, so a broken eval can't restart forever.

Usage: python3 -m poker_agent.cloud_eval --config /etc/pke.env --data /data
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

from poker_agent.cloud_run import read_env
from poker_agent.evals import MAX_ATTEMPTS, Store, battery, final_due, pending, previous
from poker_agent.notify import Telegram


class CloudEval:
    def __init__(self, store, run: str, data: Path, abs_name: str, betting: str, send, play):
        self.store, self.run, self.data, self.send, self.play = store, run, Path(data), send, play
        self.abs_dir, self.betting = self.data / "abstraction" / abs_name, betting
        self.small = f"blueprint:{self.data}/blueprints/small-v1@{self.data}/abstraction/small@small"

    def spec(self, name: str) -> str:
        return f"blueprint:{self.data}/blueprints/{name}@{self.abs_dir}@{self.betting}"

    def fetch(self, name: str) -> None:
        dest = self.data / "blueprints" / name / "checkpoint.bin"
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            self.store.download(f"snapshots/{name}/checkpoint.bin", str(dest))

    def prune(self, keep: set[str]) -> None:
        """Snapshots are 5.6 GB each: keep only the ones the next evaluation needs."""
        for d in (self.data / "blueprints").glob("*"):
            if d.name not in keep | {"small-v1"}:
                shutil.rmtree(d, ignore_errors=True)

    def start_attempt(self, name: str) -> bool:
        """Counts this boot's attempt; False (and a FAILED marker) once the limit is passed."""
        n = int((self.store.cat(f"evals/{name}/attempts") or "0").strip() or 0) + 1
        if n > MAX_ATTEMPTS:
            self.store.write(f"evals/{name}/FAILED", f"gave up after {MAX_ATTEMPTS} attempts\n")
            self.send(f"[eval] {name}: FAILED after {MAX_ATTEMPTS} attempts, skipping it "
                      f"(delete gs://.../evals/{name}/ to retry)")
            return False
        self.store.write(f"evals/{name}/attempts", f"{n}\n")
        return True

    def evaluate(self, name: str) -> None:
        names = self.store.ls("snapshots/")
        prev = previous(self.run, names, name)
        first = self.run if name == f"{self.run}-final" and self.run in names else None
        if first == prev:
            first = None
        self.prune({name, prev, first} - {None})
        self.send(f"[eval] {name}: starting on the eval VM"
                  + (f" (vs {prev})" if prev else "") + (f" (and vs {first})" if first else ""))
        for n in (name, prev, first):
            if n:
                self.fetch(n)
        matches = battery(self.small, self.spec(prev) if prev else None,
                          self.spec(first) if first else None)
        lines = []
        for i, m in enumerate(matches, 1):
            result = self.play(self.spec(name), m)
            short = result.replace(f"{self.data}/blueprints/", "").replace(f"{self.data}/abstraction/", "")
            lines.append(f"seed {m.seed}: {short}")
            self.store.write(f"evals/{name}/log.txt", "\n".join(lines) + "\n")
            self.send(f"[eval] {name} ({i}/{len(matches)})\nseed {m.seed}: {short}")
        self.store.write(f"evals/{name}/results.txt", "\n".join(lines) + "\n")
        self.send(f"[eval] {name} finished\n" + "\n".join(lines))

    def run_all(self) -> int:
        """Evaluates until nothing is pending; returns how many finished."""
        done, skipped = 0, set()
        while True:
            if final_due(self.store, self.run) and not self.store.exists(f"snapshots/{self.run}-final/checkpoint.bin"):
                self.store.copy(f"runs/{self.run}/checkpoint.bin", f"snapshots/{self.run}-final/checkpoint.bin")
            todo = [n for n in pending(self.store, self.run) if n not in skipped]
            if not todo:
                return done
            name = todo[0]
            if not self.start_attempt(name):
                skipped.add(name)
                continue
            self.evaluate(name)
            done += 1


def play_match(a: str, m) -> str:
    cmd = [sys.executable, "-m", "poker_agent.match", "--a", a, "--b", m.b,
           "--deals", str(m.deals), "--seed", str(m.seed)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = r.stdout.strip().splitlines()
    return out[-1] if r.returncode == 0 and out else f"FAILED ({r.returncode}): {r.stderr[-300:]}"


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--data", type=Path, default=Path("/data"))
    args = p.parse_args()
    e = read_env(args.config)
    tg = Telegram.from_config(args.config)
    job = CloudEval(Store(e["PROJECT"], e["BUCKET"]), e["RUN"], args.data, e["ABS"], e["BETTING"],
                    tg.send, play_match)
    try:
        n = job.run_all()
    except Exception as ex:  # noqa: BLE001 - report, then let the VM power off
        tg.send(f"[eval] eval VM error: {type(ex).__name__}: {str(ex)[-300:]}")
        raise
    print(f"evaluated {n} snapshot(s)", flush=True)


if __name__ == "__main__":
    main()

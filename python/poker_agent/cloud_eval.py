"""Eval-VM job: evaluates every snapshot without results, then returns (the VM powers off).

pk-watch starts the stopped eval VM when there is work (a pending snapshot, or a DONE run
without a final evaluation). Each boot runs this once. A snapshot that has failed
MAX_ATTEMPTS boots gets a FAILED marker and is skipped, so a broken eval can't restart forever.

Usage: python3 -m poker_agent.cloud_eval --config /etc/pke.env --data /data
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

from poker_agent.cloud_run import read_env
from poker_agent.eval_chart import render_eval_chart
from poker_agent.evals import MAX_ATTEMPTS, Store, battery, final_due, pending, previous
from poker_agent.notify import Telegram
from poker_agent.slumbot_eval import SlumbotRun, active


SEARCH_SUFFIX = "-search"  # a Slumbot run named <snapshot>-search plays that snapshot with river search


def snapshot_of(run_name: str) -> str:
    return run_name.removesuffix(SEARCH_SUFFIX)


def summarize_eval(name: str, results_text: str) -> str:
    """Concise natural-language summary of a snapshot evaluation for Telegram."""
    import re
    pat = re.compile(r"vs\s+([^:]+):\s*([+-]?\d+(?:\.\d+)?)\s*±\s*(\d+(?:\.\d+)?)\s*bb/100")
    by_opp: dict[str, list[tuple[float, float]]] = {}
    for line in results_text.splitlines():
        m = pat.search(line)
        if m:
            opp = m.group(1).split("@")[0].split("/")[-1].strip()
            by_opp.setdefault(opp, []).append((float(m.group(2)), float(m.group(3))))
    if not by_opp:
        return f"[eval] {name} finished."
    parts = []
    for opp, vals in by_opp.items():
        avg_bb = sum(b for b, _ in vals) / len(vals)
        pooled_ci = (sum(c * c for _, c in vals) ** 0.5) / len(vals)
        sig = "statistically significant" if abs(avg_bb) > pooled_ci else "within noise"
        parts.append(f"vs {opp}: {avg_bb:+.2f} ± {pooled_ci:.2f} bb/100 ({sig})")
    return f"[eval] {name} finished. Analysis: " + "; ".join(parts) + "."


class CloudEval:
    def __init__(self, store, run: str, data: Path, abs_name: str, betting: str, send, play,
                 play_slumbot=None, sleep=time.sleep, send_photo=None, baseline: str | None = None,
                 search: bool = False):
        self.store, self.run, self.data, self.send, self.play = store, run, Path(data), send, play
        self.play_slumbot, self.sleep, self.send_photo = play_slumbot, sleep, send_photo
        self.abs_dir, self.betting = self.data / "abstraction" / abs_name, betting
        self.kind = "search" if search else "blueprint"
        self.small = f"{self.kind}:{self.data}/blueprints/small-v1@{self.data}/abstraction/small@small"
        self.baselines = [tuple(b.strip().split("@", 2)) for b in (baseline or "").split(",") if b.strip()]

    def spec(self, name: str) -> str:
        return f"{self.kind}:{self.data}/blueprints/{name}@{self.abs_dir}@{self.betting}"

    def baseline_spec(self, b: tuple[str, str, str]) -> str:
        snap, abs_name, betting = b
        return f"{self.kind}:{self.data}/blueprints/{snap}@{self.data}/abstraction/{abs_name}@{betting}"

    def fetch(self, name: str) -> None:
        name = snapshot_of(name)
        dest = self.data / "blueprints" / name / "checkpoint.bin"
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.with_suffix(".tmp")
            self.store.download(f"snapshots/{name}/checkpoint.bin", str(tmp))
            os.replace(tmp, dest)

    def fetch_abs(self, abs_name: str) -> None:
        dest = self.data / "abstraction" / abs_name
        if not (dest / "meta.json").exists():
            dest.mkdir(parents=True, exist_ok=True)
            self.store.download_dir(f"abstraction/{abs_name}", str(dest))

    def prune(self, keep: set[str]) -> None:
        """Keep only the checkpoints the next evaluation (or active Slumbot run) needs."""
        keep = keep | {"small-v1"} | {snapshot_of(n) for n in active(self.store)}  # don't re-download a Slumbot run's bot
        for d in (self.data / "blueprints").glob("*"):
            if d.name not in keep:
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
        bases = [b for b in self.baselines if b[0] != name]
        base_snaps = [b[0] for b in bases]
        prev = previous(self.run, names, name)
        if prev in base_snaps:
            prev = None
        first = self.run if name == f"{self.run}-final" and self.run in names else None
        if first in (prev, *base_snaps):
            first = None
        self.prune({name})
        self.send(f"[eval] {name}: starting on the eval VM"
                  + (f" (vs {prev})" if prev else "") + (f" (and vs {first})" if first else "")
                  + (f" (and vs {', '.join(base_snaps)})" if base_snaps else ""))
        self.fetch(name)
        for _, abs_name, _ in bases:
            self.fetch_abs(abs_name)
        only_base = self.store.exists(f"snapshots/{name}/baseline_only")
        if only_base:
            matches = [m for b in bases for m in (
                battery(self.small, None, None, [self.baseline_spec(b)])[-2:]
            )]
        else:
            matches = battery(self.small, self.spec(prev) if prev else None,
                              self.spec(first) if first else None,
                              [self.baseline_spec(b) for b in bases])
        prev_log = self.store.cat(f"evals/{name}/log.txt") or ""
        existing_lines = [ln for ln in prev_log.splitlines() if ln.strip()]
        if existing_lines and len(existing_lines) <= len(matches) and all("FAILED (" not in ln for ln in existing_lines):
            lines = existing_lines
            if len(lines) < len(matches):
                self.send(f"[eval] {name}: resuming from match {len(lines) + 1}/{len(matches)}")
        else:
            lines = []
        resumed_count = len(lines)
        for i, m in enumerate(matches, 1):
            if i <= resumed_count:
                continue
            if m.b.startswith(("blueprint:", "search:")):
                opp = Path(m.b.split(":", 1)[1].split("@", 1)[0]).name
                if opp != "small-v1":
                    self.prune({name, opp})
                    self.fetch(opp)
            result = self.play(self.spec(name), m)
            short = result.replace(f"{self.data}/blueprints/", "").replace(f"{self.data}/abstraction/", "")
            lines.append(f"seed {m.seed}: {short}")
            self.store.write(f"evals/{name}/log.txt", "\n".join(lines) + "\n")
            if resumed_count > 0 and "FAILED (" not in short:
                self.store.write(f"evals/{name}/attempts", "1\n")
            self.send(f"[eval] {name} ({i}/{len(matches)})\nseed {m.seed}: {short}")
        body = "\n".join(lines) + "\n"
        self.store.write(f"evals/{name}/results.txt", body)
        summary = summarize_eval(name, body)
        sent_chart = False
        if self.send_photo:
            try:
                sent_chart = bool(self.send_photo(render_eval_chart(name, body),
                                                  caption=summary[:1024],
                                                  filename=f"eval_{name}.png"))
            except Exception:  # noqa: BLE001 - fall back to text
                sent_chart = False
        if not sent_chart:
            self.send(summary + "\n" + "\n".join(lines))

    def evals_waiting(self, skipped: set[str] = frozenset()) -> list[str]:
        if final_due(self.store, self.run) and not self.store.exists(f"snapshots/{self.run}-final/checkpoint.bin"):
            self.store.copy(f"runs/{self.run}/checkpoint.bin", f"snapshots/{self.run}-final/checkpoint.bin")
        return [n for n in pending(self.store, self.run) if n not in skipped]

    def run_all(self) -> int:
        """Evaluates pending snapshots first, then plays Slumbot runs between them, until
        nothing is left; returns how many snapshot evaluations finished."""
        done, skipped = 0, set()
        while True:
            todo = self.evals_waiting(skipped)
            if todo:
                if self.start_attempt(todo[0]):
                    self.evaluate(todo[0])
                    done += 1
                else:
                    skipped.add(todo[0])
                continue
            runs = active(self.store) if self.play_slumbot else []
            if not runs:
                return done
            name = runs[0]
            self.fetch(name)
            SlumbotRun(self.store, name, self.data / "slumbot" / f"{name}.jsonl",
                       lambda log, hands: self.play_slumbot(self.bot_env(name), log, hands),
                       self.send, self.sleep, lambda: bool(self.evals_waiting(skipped)),
                       send_photo=self.send_photo).run()

    def bot_env(self, name: str) -> dict[str, str]:
        return {"PK_BLUEPRINT_DIR": str(self.data / "blueprints" / snapshot_of(name)),
                "PK_ABSTRACTION_DIR": str(self.abs_dir), "PK_BETTING": self.betting,
                "PK_SLUMBOT_BOT": "search" if name.endswith(SEARCH_SUFFIX) else "blueprint"}


def play_match(a: str, m) -> str:
    cmd = [sys.executable, "-m", "poker_agent.match", "--a", a, "--b", m.b,
           "--deals", str(m.deals), "--seed", str(m.seed)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = r.stdout.strip().splitlines()
    return out[-1] if r.returncode == 0 and out else f"FAILED ({r.returncode}): {r.stderr[-300:]}"


def play_slumbot(env: dict[str, str], log: Path, hands: int) -> int:
    cmd = [sys.executable, "-m", "poker_agent.play", "--bot", env.get("PK_SLUMBOT_BOT", "blueprint"),
           "--hands", str(hands), "--log", str(log)]
    return subprocess.run(cmd, env={**os.environ, **env}).returncode


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--data", type=Path, default=Path("/data"))
    args = p.parse_args()
    e = read_env(args.config)
    tg = Telegram.from_config(args.config)
    job = CloudEval(Store(e["PROJECT"], e["BUCKET"]), e["RUN"], args.data, e["ABS"], e["BETTING"],
                    tg.send, play_match, play_slumbot, send_photo=tg.send_photo,
                    baseline=e.get("EVAL_BASELINE") or None,
                    search=e.get("EVAL_SEARCH", "").lower() in ("1", "true", "yes"))
    try:
        n = job.run_all()
    except Exception as ex:  # noqa: BLE001 - report, then let the VM power off
        tg.send(f"[eval] eval VM error: {type(ex).__name__}: {str(ex)[-300:]}")
        raise
    print(f"evaluated {n} snapshot(s)", flush=True)


if __name__ == "__main__":
    main()

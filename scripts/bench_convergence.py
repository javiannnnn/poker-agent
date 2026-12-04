#!/usr/bin/env python3
"""Fixed-wall-clock HUNL convergence & throughput comparison across training flag presets."""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUILD = Path.home() / ".cache/poker_agent/build-native"
DEFAULT_ABS = Path.home() / ".cache/poker_agent/abstraction/small"

FINAL_RE = re.compile(r"\[final\] iteration (\d+), elapsed ([\d.e+-]+) s, ([\d.e+-]+) it/s, nonfinite (\d+)")


def train_preset(pk_train: Path, abs_dir: Path, betting: str, out_dir: Path, minutes: float,
                 threads: int, seed: int, flags: list[str]) -> dict:
    cmd = [
        str(pk_train),
        "--name", out_dir.name,
        "--abstraction", str(abs_dir),
        "--betting", betting,
        "--threads", str(threads),
        "--seed", str(seed),
        "--minutes", f"{minutes:.4f}",
        "--checkpoint-minutes", "999",
        "--out", str(out_dir),
        *flags,
    ]
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True, check=False)
    dt = time.monotonic() - t0
    if r.returncode != 0:
        raise RuntimeError(f"pk_train failed:\n{r.stdout}\n{r.stderr}")
    m = FINAL_RE.search(r.stdout)
    if not m:
        raise RuntimeError(f"unparsed pk_train output:\n{r.stdout}")
    return {
        "iterations": int(m.group(1)),
        "elapsed": float(m.group(2)),
        "ips": float(m.group(3)),
        "nonfinite": int(m.group(4)),
        "wall_s": dt,
    }


def play_match(spec_a: str, spec_b: str, deals: int, seed: int) -> str:
    cmd = [
        sys.executable, "-m", "poker_agent.match",
        "--a", spec_a, "--b", spec_b,
        "--deals", str(deals), "--seed", str(seed), "--threads", "0",
    ]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if r.returncode != 0:
        raise RuntimeError(f"match failed:\n{r.stdout}\n{r.stderr}")
    return r.stdout.strip()


def run_lbr(spec: str, deals: int, workers: int) -> str:
    cmd = [
        sys.executable, "-m", "poker_agent.lbr",
        "--bot", spec, "--deals", str(deals), "--rounds", "3-4", "--workers", str(workers),
    ]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, check=False)
    if r.returncode != 0:
        raise RuntimeError(f"lbr failed:\n{r.stdout}\n{r.stderr}")
    return r.stdout.strip()


def build_presets() -> dict[str, list[str]]:
    return {
        "old": [
            "--prune-after", "2000000",
            "--prune-thresholds", "-1e7,-2e6,-5e5,-2e5",
            "--strategy-every", "8",
            "--discount-every", "2000000",
            "--discount-until", "4000000",
            "--dcfr-alpha", "1.5",
            "--dcfr-beta", "0.5",
            "--strategy-weight-gamma", "1.0",
            "--strategy-weight-period", "5000000",
        ],
        "pot_b05": [
            "--prune-after", "2000000",
            "--prune-pot-scales", "3000,1000,350,150",
            "--strategy-every", "8",
            "--discount-every", "2000000",
            "--discount-progressive",
            "--dcfr-alpha", "1.5",
            "--dcfr-beta", "0.5",
            "--strategy-weight-gamma", "2.0",
            "--strategy-weight-period", "5000000",
        ],
        "pot_b00": [
            "--prune-after", "2000000",
            "--prune-pot-scales", "3000,1000,350,150",
            "--strategy-every", "8",
            "--discount-every", "2000000",
            "--discount-progressive",
            "--dcfr-alpha", "1.5",
            "--dcfr-beta", "0.0",
            "--strategy-weight-gamma", "2.0",
            "--strategy-weight-period", "5000000",
        ],
    }


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build-dir", type=Path, default=DEFAULT_BUILD)
    p.add_argument("--abs-dir", type=Path, default=DEFAULT_ABS)
    p.add_argument("--betting", default="small")
    p.add_argument("--minutes", type=float, default=0.75)
    p.add_argument("--threads", type=int, default=14)
    p.add_argument("--deals", type=int, default=30000)
    p.add_argument("--lbr-deals", type=int, default=2000)
    p.add_argument("--presets", default="old,pot_b05,pot_b00")
    p.add_argument("--seed", type=int, default=42)
    args = p.parse_args()

    pk_train = args.build_dir / "pk_train"
    presets = build_presets()
    names = [x.strip() for x in args.presets.split(",") if x.strip()]
    for n in names:
        if n not in presets:
            raise SystemExit(f"unknown preset {n}: {list(presets)}")

    tmp_root = Path.home() / ".cache/poker_agent/bench_tmp"
    tmp_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="pk_conv_", dir=tmp_root))
    try:
        dirs: dict[str, Path] = {}
        for n in names:
            d = work / n
            d.mkdir()
            dirs[n] = d
            res = train_preset(pk_train, args.abs_dir, args.betting, d, args.minutes,
                               args.threads, args.seed, presets[n])
            print(f"[{n}] iters={res['iterations']:,} ips={res['ips']/1e6:.3f}M/s nf={res['nonfinite']}", flush=True)

        specs = {n: f"blueprint:{dirs[n]}@{args.abs_dir}@{args.betting}" for n in names}
        for i in range(len(names)):
            for j in range(i + 1, len(names)):
                a, b = names[i], names[j]
                print(f"--- H2H ({b} vs {a}, {args.deals*2:,} hands) ---", flush=True)
                print(play_match(specs[b], specs[a], args.deals, seed=1), flush=True)

        for n in names:
            print(f"--- {n} vs checkcall (10,000 hands) ---", flush=True)
            print(play_match(specs[n], "checkcall", 5000, seed=1), flush=True)

        if args.lbr_deals > 0:
            for n in names:
                print(f"--- LBR rounds 3-4 ({n}, {args.lbr_deals*2:,} hands) ---", flush=True)
                print(run_lbr(specs[n], args.lbr_deals, args.threads), flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()

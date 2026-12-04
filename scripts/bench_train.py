#!/usr/bin/env python3
"""Repeatable training benchmark harness for pk_train (throughput, memory, save I/O, Kuhn exploitability)."""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUILD = Path.home() / ".cache/poker_agent/build-native"
DEFAULT_ABS_ROOT = Path.home() / ".cache/poker_agent/abstraction"

HDR_RE = re.compile(
    r"tree nodes (\d+), infoset-actions (\d+), memory ([\d.e+-]+) GB, threads (\d+)"
)
FINAL_RE = re.compile(
    r"\[final\] iteration (\d+), elapsed ([\d.e+-]+) s, ([\d.e+-]+) it/s, nonfinite (\d+)"
)
KUHN_RE = re.compile(r"kuhn exploitability untrained ([\d.e+-]+) trained ([\d.e+-]+) value_p0 ([-\d.e+-]+)")


def run_one_train(
    pk_train: Path,
    abs_dir: Path,
    betting: str,
    threads: int,
    iterations: int,
    extra_flags: list[str],
    seed: int,
    tmp_root: Path,
) -> dict:
    tmp_root.mkdir(parents=True, exist_ok=True)
    out_dir = Path(tempfile.mkdtemp(prefix="pk_bench_", dir=tmp_root))
    try:
        cmd = [
            str(pk_train),
            "--name", "bench",
            "--abstraction", str(abs_dir),
            "--betting", betting,
            "--threads", str(threads),
            "--seed", str(seed),
            "--iterations", str(iterations),
            "--checkpoint-minutes", "999",
            "--out", str(out_dir),
            *extra_flags,
        ]
        t_proc_start = time.monotonic()
        proc = subprocess.Popen(
            cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1
        )
        lines: list[str] = []
        t_train_start: float | None = None
        t_save_start: float | None = None
        ckpt_probe = out_dir / "checkpoint.new.bin.tmp"
        ckpt_new = out_dir / "checkpoint.new.bin"
        ckpt_bin = out_dir / "checkpoint.bin"

        assert proc.stdout is not None
        # Read header line (printed right before training starts), then poll for final save start.
        while True:
            line = proc.stdout.readline()
            if not line:
                break
            lines.append(line.rstrip("\n"))
            if t_train_start is None and "tree nodes " in line:
                t_train_start = time.monotonic()
                break

        # While training runs, poll lightly (5 ms) for checkpoint file appearance to separate train time from disk save.
        while proc.poll() is None:
            if t_save_start is None and (ckpt_probe.exists() or ckpt_new.exists() or ckpt_bin.exists()):
                t_save_start = time.monotonic()
                break
            time.sleep(0.005)

        rest, _ = proc.communicate()
        t_end = time.monotonic()
        if rest:
            lines.extend(l for l in rest.splitlines() if l.strip())

        output = "\n".join(lines)
        if proc.returncode != 0:
            raise RuntimeError(f"pk_train failed (rc={proc.returncode}):\n{output}")

        hm = HDR_RE.search(output)
        fm = FINAL_RE.search(output)
        if not hm or not fm:
            raise RuntimeError(f"could not parse pk_train output:\n{output}")

        nodes = int(hm.group(1))
        ia = int(hm.group(2))
        mem_gb = float(hm.group(3))
        iters = int(fm.group(1))
        total_el = float(fm.group(2))
        total_ips = float(fm.group(3))
        nonfinite = int(fm.group(4))

        if t_train_start is None:
            t_train_start = t_proc_start
        if t_save_start is None:
            t_save_start = t_end
        train_s = max(1e-6, t_save_start - t_train_start)
        save_s = max(0.0, t_end - t_save_start)
        train_ips = iters / train_s
        ckpt_bytes = ckpt_bin.stat().st_size if ckpt_bin.exists() else 0

        return {
            "nodes": nodes,
            "infoset_actions": ia,
            "memory_gb": mem_gb,
            "ckpt_gb": ckpt_bytes / 1e9,
            "iterations": iters,
            "train_s": train_s,
            "save_s": save_s,
            "total_el_s": total_el,
            "train_ips": train_ips,
            "total_ips": total_ips,
            "nonfinite": nonfinite,
        }
    finally:
        shutil.rmtree(out_dir, ignore_errors=True)


def run_kuhn_check(pk_tests: Path) -> dict:
    r = subprocess.run(
        [str(pk_tests), "--gtest_filter=MccfrKuhn.UntrainedStrategyIsExploitable"],
        capture_output=True, text=True, check=False,
    )
    if r.returncode != 0:
        raise RuntimeError(f"kuhn test failed:\n{r.stdout}\n{r.stderr}")
    m = KUHN_RE.search(r.stdout)
    if not m:
        raise RuntimeError(f"kuhn output missing:\n{r.stdout}")
    return {
        "untrained_exploitability": float(m.group(1)),
        "trained_exploitability": float(m.group(2)),
        "value_p0": float(m.group(3)),
    }


def bench_workload(
    name: str,
    pk_train: Path,
    abs_dir: Path,
    betting: str,
    threads: int,
    iterations: int,
    runs: int,
    extra_flags: list[str],
    tmp_root: Path,
) -> dict:
    samples = []
    errors = 0
    for r in range(runs):
        try:
            s = run_one_train(pk_train, abs_dir, betting, threads, iterations, extra_flags, seed=100 + r, tmp_root=tmp_root)
            if s["nonfinite"] != 0 or s["iterations"] <= 0:
                errors += 1
            samples.append(s)
        except Exception as e:
            errors += 1
            print(f"[{name}] run {r} error: {e}", file=sys.stderr)
    if not samples:
        return {"name": name, "runs": 0, "errors": errors, "threads": threads}
    ips_list = [s["train_ips"] for s in samples]
    tot_list = [s["total_ips"] for s in samples]
    save_list = [s["save_s"] for s in samples]
    it_list = [s["iterations"] for s in samples]
    return {
        "name": name,
        "runs": len(samples),
        "errors": errors,
        "threads": threads,
        "nodes": samples[0]["nodes"],
        "infoset_actions": samples[0]["infoset_actions"],
        "memory_gb": samples[0]["memory_gb"],
        "ckpt_gb": samples[0]["ckpt_gb"],
        "median_train_ips": statistics.median(ips_list),
        "min_train_ips": min(ips_list),
        "max_train_ips": max(ips_list),
        "median_total_ips": statistics.median(tot_list),
        "median_save_s": statistics.median(save_list),
        "median_iters": int(statistics.median(it_list)),
        "samples": samples,
    }


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build-dir", type=Path, default=DEFAULT_BUILD)
    p.add_argument("--abs-root", type=Path, default=DEFAULT_ABS_ROOT)
    p.add_argument("--threads", type=int, default=os.cpu_count() or 14)
    p.add_argument("--runs", type=int, default=5)
    p.add_argument("--dram-runs", type=int, default=3)
    p.add_argument("--iters", type=int, default=6000000)
    p.add_argument("--dram-iters", type=int, default=6000000)
    p.add_argument("--workloads", default="large_small,med500")
    p.add_argument("--tmp-root", type=Path, default=Path.home() / ".cache/poker_agent/bench_tmp")
    p.add_argument("--preset", choices=["base", "pot_dcfr"], default="base")
    p.add_argument("--ab-baseline", type=Path, default=None,
                   help="Optional baseline pk_train binary to run interleaved (A, B, A, B, ...) against.")
    p.add_argument("--extra-flags", default="")
    p.add_argument("--json-out", type=Path, default=None)
    args = p.parse_args()

    pk_train = args.build_dir / "pk_train"
    pk_tests = args.build_dir / "pk_tests"
    if not pk_train.exists():
        raise SystemExit(f"missing {pk_train}")

    load1, load5, load15 = os.getloadavg()
    print(f"host: nproc={os.cpu_count()}, loadavg={load1:.2f}/{load5:.2f}/{load15:.2f}")

    extra = args.extra_flags.split() if args.extra_flags.strip() else []
    old_flags = [
        "--prune-after", "1000000",
        "--prune-thresholds", "-1e7,-2e6,-5e5,-2e5",
        "--strategy-every", "8",
        "--discount-every", "5000000",
        "--discount-until", "100000000",
        "--strategy-weight-gamma", "1.0",
        "--strategy-weight-period", "100000000",
        *extra,
    ]
    pot_flags = [
        "--prune-after", "1000000",
        "--prune-pot-scales", "3000,1000,350,150",
        "--strategy-every", "8",
        "--discount-every", "5000000",
        "--discount-progressive",
        "--strategy-weight-gamma", "2.0",
        "--strategy-weight-period", "100000000",
        *extra,
    ]
    base_flags = pot_flags if args.preset == "pot_dcfr" else old_flags

    if args.ab_baseline is not None:
        ab_out: dict = {"host": {"nproc": os.cpu_count(), "load1": load1}, "ab": {}}
        wl_specs = [
            ("large_small", args.abs_root / "small", "large_lean", args.iters, args.runs),
            ("med500", args.abs_root / "medium500", "medium", args.dram_iters, args.dram_runs),
        ]
        selected = [w.strip() for w in args.workloads.split(",") if w.strip()]
        for wl_name, abs_dir, betting, iters, runs in wl_specs:
            if wl_name not in selected:
                continue
            a_samples, b_same_samples, b_pot_samples = [], [], []
            for r in range(runs):
                seed = 200 + r
                a_samples.append(run_one_train(args.ab_baseline, abs_dir, betting, args.threads, iters, old_flags, seed, args.tmp_root))
                b_same_samples.append(run_one_train(pk_train, abs_dir, betting, args.threads, iters, old_flags, seed, args.tmp_root))
                b_pot_samples.append(run_one_train(pk_train, abs_dir, betting, args.threads, iters, pot_flags, seed, args.tmp_root))
            def summ(xs):
                ips = [x["train_ips"] for x in xs]
                sv = [x["save_s"] for x in xs]
                return {
                    "runs": len(xs),
                    "errors": sum(1 for x in xs if x["nonfinite"] != 0 or x["iterations"] <= 0),
                    "mem_gb": xs[0]["memory_gb"],
                    "ckpt_gb": xs[0]["ckpt_gb"],
                    "median_ips": statistics.median(ips),
                    "min_ips": min(ips),
                    "max_ips": max(ips),
                    "median_save_s": statistics.median(sv),
                }
            sa, sb_same, sb_pot = summ(a_samples), summ(b_same_samples), summ(b_pot_samples)
            d_same = (sb_same["median_ips"] / sa["median_ips"] - 1.0) * 100.0
            d_pot = (sb_pot["median_ips"] / sa["median_ips"] - 1.0) * 100.0
            d_mem = (sb_same["mem_gb"] / sa["mem_gb"] - 1.0) * 100.0
            ab_out["ab"][wl_name] = {"baseline": sa, "opt_same_flags": sb_same, "opt_pot_dcfr": sb_pot}
            print(f"=== INTERLEAVED A/B [{wl_name}] runs={runs} iters={iters:,} t={args.threads} ===")
            print(f"  baseline (HEAD)    : {sa['median_ips']/1e6:.3f}M/s ({sa['min_ips']/1e6:.3f}..{sa['max_ips']/1e6:.3f}) mem={sa['mem_gb']:.3f}GB save={sa['median_save_s']:.2f}s err={sa['errors']}")
            print(f"  opt (same flags)   : {sb_same['median_ips']/1e6:.3f}M/s ({sb_same['min_ips']/1e6:.3f}..{sb_same['max_ips']/1e6:.3f}) [{d_same:+.1f}%] mem={sb_same['mem_gb']:.3f}GB [{d_mem:+.1f}%] save={sb_same['median_save_s']:.2f}s err={sb_same['errors']}")
            print(f"  opt (pot+progDCFR) : {sb_pot['median_ips']/1e6:.3f}M/s ({sb_pot['min_ips']/1e6:.3f}..{sb_pot['max_ips']/1e6:.3f}) [{d_pot:+.1f}%] mem={sb_pot['mem_gb']:.3f}GB [{d_mem:+.1f}%] save={sb_pot['median_save_s']:.2f}s err={sb_pot['errors']}")
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(ab_out, indent=2) + "\n")
        return

    selected = [w.strip() for w in args.workloads.split(",") if w.strip()]
    results: dict = {"host": {"nproc": os.cpu_count(), "load1": load1}, "workloads": {}}

    def fmt_res(label: str, res: dict) -> str:
        if res.get("runs", 0) == 0:
            return f"[{label}] FAILED runs=0 errors={res['errors']}"
        return (
            f"[{label}] t={res['threads']} runs={res['runs']} errors={res['errors']} "
            f"mem={res['memory_gb']:.3f}GB ckpt={res['ckpt_gb']:.3f}GB "
            f"train_ips={res['median_train_ips']/1e6:.3f}M/s "
            f"(range {res['min_train_ips']/1e6:.3f}..{res['max_train_ips']/1e6:.3f}M/s) "
            f"save={res['median_save_s']:.2f}s iters={res['median_iters']:,}"
        )

    if "large_small" in selected:
        res = bench_workload(
            "large_lean_x_small",
            pk_train,
            args.abs_root / "small",
            "large_lean",
            args.threads,
            args.iters,
            args.runs,
            base_flags,
            args.tmp_root,
        )
        results["workloads"]["large_small"] = res
        print(fmt_res("large_lean x small", res))

    if "med500" in selected:
        res = bench_workload(
            "medium_x_medium500",
            pk_train,
            args.abs_root / "medium500",
            "medium",
            args.threads,
            args.dram_iters,
            args.dram_runs,
            base_flags,
            args.tmp_root,
        )
        results["workloads"]["med500"] = res
        print(fmt_res("medium x medium500", res))

    if "small_1t" in selected:
        res = bench_workload(
            "large_lean_x_small_1t",
            pk_train,
            args.abs_root / "small",
            "large_lean",
            1,
            max(1000000, args.iters // 6),
            3,
            base_flags,
            args.tmp_root,
        )
        results["workloads"]["small_1t"] = res
        print(fmt_res("large_lean x small 1t", res))

    if pk_tests.exists():
        kuhn = run_kuhn_check(pk_tests)
        results["kuhn"] = kuhn
        print(
            f"[kuhn 200k] exploitability={kuhn['trained_exploitability']:.6f} "
            f"value_p0={kuhn['value_p0']:.6f}"
        )

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()

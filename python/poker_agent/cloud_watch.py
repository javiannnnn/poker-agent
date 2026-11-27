"""Local watcher: restarts the spot VM after preemption; never creates or deletes anything.

The VM enforces the hour budget itself (cloud_run). This watcher only restarts a stopped VM,
stops one that has run past the cap (a backstop), and exits once the run is DONE or ERROR.

Usage: python -m poker_agent.cloud_watch --config infra/config.env [--every 120]
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import time
from dataclasses import dataclass

from poker_agent.cloud_run import read_env
from poker_agent.evals import Store, final_due, next_snapshot_name, pending
from poker_agent.slumbot_eval import active
from poker_agent.notify import Telegram

CAP_SLACK_HOURS = 0.25
PROGRESS_EVERY_HOURS = 24
DAILY_EVAL_HOURS = 24
FINAL_RESULTS = ("done", "error", "stopped-at-cap")
CHECKPOINT_RE = re.compile(r"\[checkpoint\] iteration (\d+), elapsed [\d.e+]+ s, ([\d.e+]+) it/s, nonfinite (\d+)")


class CapacityError(RuntimeError):
    pass


@dataclass(frozen=True)
class WatchConfig:
    project: str
    zone: str
    instance: str
    bucket: str
    run: str
    max_hours: float
    price: float
    eval_instance: str = ""  # stopped eval VM to start when there is work; empty = off

    @property
    def prefix(self) -> str:
        return f"gs://{self.bucket}/runs/{self.run}"


def load_config(path) -> WatchConfig:
    e = read_env(path)
    return WatchConfig(project=e["PROJECT"], zone=e["ZONE"], instance=e["INSTANCE"], bucket=e["BUCKET"],
                       run=e["RUN"], max_hours=float(e["MAX_HOURS"]), price=float(e["PRICE"]),
                       eval_instance=e.get("EVAL_INSTANCE", ""))


def used_hours(gc, cfg: WatchConfig) -> float:
    raw = gc.cat(f"{cfg.prefix}/ledger.json")
    return json.loads(raw)["used_seconds"] / 3600 if raw else 0.0


def poll_once(gc, cfg: WatchConfig) -> str:
    """One of: done, error, started, capacity-retry, stopped-at-cap, running, waiting."""
    if gc.cat(f"{cfg.prefix}/DONE") is not None:
        return "done"
    if gc.cat(f"{cfg.prefix}/ERROR") is not None:
        return "error"
    status = gc.status(cfg.instance, cfg.zone)
    if status in ("TERMINATED", "STOPPED"):
        try:
            gc.start(cfg.instance, cfg.zone)
        except CapacityError:
            return "capacity-retry"
        return "started"
    if status == "RUNNING":
        if used_hours(gc, cfg) > cfg.max_hours + CAP_SLACK_HOURS:
            gc.stop(cfg.instance, cfg.zone)
            return "stopped-at-cap"
        return "running"
    return "waiting"  # PROVISIONING, STAGING, STOPPING, SUSPENDING, ...


def poll_eval(gc, store, cfg: WatchConfig) -> str:
    """One of: off, vm-failed, idle, started, busy, capacity-retry. Starts the eval VM if there is work."""
    if not cfg.eval_instance:
        return "off"
    if store.exists("evals/_vm/FAILED"):  # written by eval_startup.sh after 3 failed boots
        return "vm-failed"
    if not pending(store, cfg.run) and not final_due(store, cfg.run) and not active(store):
        return "idle"  # (an unfinished Slumbot run is work too: restart it after a preemption)
    if gc.status(cfg.eval_instance, cfg.zone) in ("TERMINATED", "STOPPED"):
        try:
            gc.start(cfg.eval_instance, cfg.zone)
        except CapacityError:
            return "capacity-retry"
        return "started"
    return "busy"


def action_needed(result: str, ev: str, cfg: WatchConfig) -> str:
    if result == "error":
        return "Action needed: training errored; check train.log and restart."
    if result == "done":
        return "Action needed: training finished; run fetch_result.sh then teardown.sh."
    if ev == "vm-failed":
        return f"Action needed: pk-eval failed 3 boots; delete gs://{cfg.bucket}/evals/_vm/FAILED to retry."
    if result == "capacity-retry":
        return "Action needed: none unless capacity-retry persists (switch zone if needed)."
    return "Action needed: none."


def format_iters(n: int) -> str:
    if n >= 1_000_000_000:
        return f"{n / 1_000_000_000:.1f}b"
    if n >= 1_000_000:
        return f"{n / 1_000_000:.1f}m"
    return f"{n:,}"


def progress_message(gc, cfg: WatchConfig, result: str, ev: str = "idle") -> str:
    """Status line for Telegram: last checkpoint from train.log, budget used, spend, and action items."""
    h = used_hours(gc, cfg)
    lines = [f"[{cfg.run}] {result}",
             f"{h:.1f}/{cfg.max_hours:g} h used, ~${h * cfg.price:.2f} spent"]
    found = CHECKPOINT_RE.findall(gc.cat(f"{cfg.prefix}/train.log") or "")
    if found:
        it, rate, nonfinite = found[-1]
        lines.append(f"checkpoint: iteration {format_iters(int(it))}, {float(rate) / 1e6:.2f}M it/s, nonfinite {nonfinite}")
    else:
        lines.append("no checkpoint in train.log yet")
    lines.append(action_needed(result, ev, cfg))
    return "\n".join(lines)


class ProgressPinger:
    """Sends a progress message at startup, every `every_hours`, and on a final result."""

    def __init__(self, send, every_hours: float = PROGRESS_EVERY_HOURS, clock=time.monotonic):
        self.send, self.every, self.clock = send, every_hours * 3600, clock
        self.last: float | None = None
        self.final_sent = False

    def maybe_send(self, result: str, message) -> None:
        now = self.clock()
        final = result in FINAL_RESULTS
        if final and self.final_sent:
            return  # the watcher keeps polling after DONE while the final eval runs
        if final or self.last is None or now - self.last >= self.every:
            self.last, self.final_sent = now, final
            try:
                self.send(message())
            except Exception as e:  # noqa: BLE001 - a notification must never stop the watcher
                print(f"progress ping failed: {type(e).__name__}: {e}", flush=True)


class Gcloud:
    def __init__(self, project: str):
        self.project = project

    def _run(self, *args: str, check: bool = True) -> subprocess.CompletedProcess:
        return subprocess.run(["gcloud", *args, f"--project={self.project}"], capture_output=True,
                              text=True, check=check)

    def status(self, instance: str, zone: str) -> str:
        return self._run("compute", "instances", "describe", instance, f"--zone={zone}",
                         "--format=value(status)").stdout.strip()

    def start(self, instance: str, zone: str) -> None:
        r = self._run("compute", "instances", "start", instance, f"--zone={zone}", "--async", check=False)
        if r.returncode != 0:
            if "ZONE_RESOURCE_POOL_EXHAUSTED" in r.stderr or "does not have enough resources" in r.stderr:
                raise CapacityError(r.stderr.strip())
            raise RuntimeError(r.stderr.strip())

    def stop(self, instance: str, zone: str) -> None:
        self._run("compute", "instances", "stop", instance, f"--zone={zone}", "--async")

    def cat(self, path: str) -> str | None:
        r = self._run("storage", "cat", path, check=False)
        return r.stdout if r.returncode == 0 else None


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--every", type=float, default=120)
    args = p.parse_args()
    cfg = load_config(args.config)
    gc = Gcloud(cfg.project)
    tg = Telegram.from_config(args.config)
    pinger = ProgressPinger(tg.send)
    store = Store(cfg.project, cfg.bucket)
    last_daily_eval = time.monotonic()
    while True:
        try:
            result = poll_once(gc, cfg)
        except (RuntimeError, subprocess.CalledProcessError) as e:
            result = f"gcloud-error: {e}"
        h = used_hours(gc, cfg)
        print(f"{time.strftime('%Y-%m-%d %H:%M:%S')} {result:15} {h:7.2f}/{cfg.max_hours:g} h  "
              f"~{h * cfg.price:6.2f} spent", flush=True)
        if (result == "running" and cfg.eval_instance
                and time.monotonic() - last_daily_eval >= DAILY_EVAL_HOURS * 3600):
            try:
                if (not pending(store, cfg.run) and not final_due(store, cfg.run)
                        and store.exists(f"runs/{cfg.run}/checkpoint.bin")):
                    snap = next_snapshot_name(cfg.run, store.ls("snapshots/"))
                    store.copy(f"runs/{cfg.run}/checkpoint.bin", f"snapshots/{snap}/checkpoint.bin")
                    last_daily_eval = time.monotonic()
            except Exception as e:  # noqa: BLE001 - daily eval scheduling must not stop watcher
                print(f"daily eval snapshot failed: {e}", flush=True)
        try:
            ev = poll_eval(gc, store, cfg)
        except (RuntimeError, subprocess.CalledProcessError) as e:
            ev = f"gcloud-error: {e}"
        pinger.maybe_send(result, lambda: progress_message(gc, cfg, result, ev))
        if ev != "idle" and ev != "off":
            print(f"{time.strftime('%Y-%m-%d %H:%M:%S')} eval {ev}", flush=True)
        if ev == "started":
            tg.send(f"[eval] started {cfg.eval_instance} for a pending snapshot")
        if result == "error" or (result == "done" and ev in ("idle", "off", "vm-failed")):
            return  # after DONE, keep going until the final checkpoint has been evaluated
        time.sleep(args.every)


if __name__ == "__main__":
    main()

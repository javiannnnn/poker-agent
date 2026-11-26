"""Laptop (WSL) Telegram listener: /status and /eval. Evaluations themselves run on the eval VM.

/eval copies the live checkpoint to the next snapshots/<RUN>-<n> (server side) and starts the
eval VM; /eval <name> deletes that snapshot's results and starts the VM to re-run it. pk-watch
also starts the VM for any pending snapshot (and the final checkpoint), so evals don't depend
on this listener; only the command replies do.

Usage: python -m poker_agent.auto_eval --config infra/config.env
"""
from __future__ import annotations

import argparse
import json
import subprocess
import threading

from poker_agent import cloud_watch
from poker_agent.cloud_run import read_env
from poker_agent.eval_chart import render_eval_chart, render_slumbot_chart
from poker_agent.evals import Store, latest_result, next_snapshot_name, ordered, pending
from poker_agent.slumbot_eval import active
from poker_agent.notify import Telegram
from poker_agent.tg_commands import Commands, listen


class Listener:
    def __init__(self, config: str, tg: Telegram | None = None):
        self.config, self.tg = config, tg
        e = read_env(config)
        self.run, self.zone, self.eval_instance = e["RUN"], e["ZONE"], e.get("EVAL_INSTANCE", "pk-eval")
        self.store = Store(e["PROJECT"], e["BUCKET"])
        self.gc = cloud_watch.Gcloud(e["PROJECT"])
        self.lock = threading.Lock()

    def snapshots(self) -> list[str]:
        return self.store.ls("snapshots/")

    def start_eval_vm(self) -> str:
        status = self.gc.status(self.eval_instance, self.zone)
        if status in ("TERMINATED", "STOPPED"):
            self.gc.start(self.eval_instance, self.zone)
            return f"started {self.eval_instance}"
        return f"{self.eval_instance} is {status}; it (or pk-watch) will pick this up"

    def request(self, name: str | None) -> str:
        with self.lock:
            if name is None:
                name = next_snapshot_name(self.run, self.snapshots())
                self.store.copy(f"runs/{self.run}/checkpoint.bin", f"snapshots/{name}/checkpoint.bin")
                msg = f"created snapshot {name}"
            else:
                self.store.rm(f"evals/{name}/")
                msg = f"cleared results of {name} for a re-run"
            return f"{msg}; {self.start_eval_vm()}"

    def slumbot(self, name: str | None, hands: int) -> str:
        """Start (or retarget) a Slumbot run. One run at a time: Slumbot's etiquette is one session."""
        with self.lock:
            name = name or ordered(self.run, self.snapshots())[-1]  # latest in training order
            running = active(self.store)
            if running and running != [name]:
                return f"a Slumbot run is already going ({running[0]}); one session at a time"
            if self.store.exists(f"slumbot/{name}/DONE") or self.store.exists(f"slumbot/{name}/FAILED"):
                self.store.rm(f"slumbot/{name}/DONE")
                self.store.rm(f"slumbot/{name}/FAILED")
            self.store.write(f"slumbot/{name}/target", f"{hands}\n")
            verb = "retargeted" if running else "queued"
            return (f"{verb} {name} vs Slumbot to {hands:,} hands (~{hands / 1000:.0f} h at ~1,000 hands/h; "
                    f"snapshot evals run first); {self.start_eval_vm()}")

    def slumbot_eval(self, hands: int = 20_000, search: bool = True) -> str:
        """Create a fresh mid-run snapshot and immediately queue a Slumbot run on it."""
        with self.lock:
            running = active(self.store)
            if running:
                return f"a Slumbot run is already going ({running[0]}); one session at a time"
            snap = next_snapshot_name(self.run, self.snapshots())
            self.store.copy(f"runs/{self.run}/checkpoint.bin", f"snapshots/{snap}/checkpoint.bin")
            run_name = f"{snap}-search" if search else snap
            self.store.write(f"slumbot/{run_name}/target", f"{hands}\n")
            return (f"created snapshot {snap} and queued {run_name} vs Slumbot for {hands:,} hands "
                    f"(~{hands / 1500:.1f} h at ~1,500 hands/h; snapshot eval runs first); {self.start_eval_vm()}")

    def status(self) -> str:
        cfg = cloud_watch.load_config(self.config)
        lines = [cloud_watch.progress_message(self.gc, cfg, "status"),
                 f"train VM: {self.gc.status(cfg.instance, self.zone) or 'missing'}",
                 f"eval VM: {self.gc.status(self.eval_instance, self.zone) or 'missing'}"]
        todo = pending(self.store, self.run)
        if todo:
            lines.append(f"pending: {', '.join(todo)}")
        for n in active(self.store):
            target_str = (self.store.cat(f"slumbot/{n}/target") or "?").strip()
            lines.append((self.store.cat(f"slumbot/{n}/summary.txt") or f"{n} vs Slumbot: starting").strip()
                         + f" (target {target_str})")
            if self.tg:
                raw = self.store.cat(f"slumbot/{n}/hands.jsonl") or ""
                recs = [json.loads(l) for l in raw.splitlines() if l.strip().startswith("{")]
                if len(recs) >= 2:
                    t_int = int(target_str) if target_str.isdigit() else None
                    self.tg.send_photo(render_slumbot_chart(n, recs, t_int),
                                       caption=f"[slumbot] {n} ({len(recs):,} hands)",
                                       filename=f"slumbot_{n}.png")
        latest = latest_result(self.store, self.run)
        if latest:
            if self.tg and self.tg.send_photo(render_eval_chart(latest[0], latest[1]),
                                              caption=f"[eval] {latest[0]}",
                                              filename=f"eval_{latest[0]}.png"):
                lines.append(f"latest eval chart sent ({latest[0]})")
            else:
                lines.append(f"latest results ({latest[0]}):\n{latest[1].strip()}")
        return "\n".join(lines)


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", required=True)
    p.add_argument("--every", help=argparse.SUPPRESS)  # ignored; accepted for old service units
    args = p.parse_args()
    tg = Telegram.from_config(args.config)
    if not tg.enabled:
        raise SystemExit("TELEGRAM_TOKEN / TELEGRAM_CHAT_ID not configured")
    lst = Listener(args.config, tg=tg)
    tg.send("[bot] listening for /status /eval /slumbot /slumboteval /help (evals run on the eval VM)")
    try:
        listen(tg, Commands(tg.chat_id, lst.status, lst.request, lst.snapshots, lst.slumbot, lst.slumbot_eval))
    except subprocess.CalledProcessError as e:
        tg.send(f"[bot] listener crashed: gcloud {e.returncode}")
        raise


if __name__ == "__main__":
    main()

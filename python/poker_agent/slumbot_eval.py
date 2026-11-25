"""Long Slumbot runs on the eval VM, in resumable chunks of `play` subprocesses.

GCS layout:
  gs://$BUCKET/slumbot/<name>/target       hands wanted (rewrite it to extend or shorten a run)
  gs://$BUCKET/slumbot/<name>/hands.jsonl  every hand record so far (uploaded after each chunk)
  gs://$BUCKET/slumbot/<name>/summary.txt  latest totals
  gs://$BUCKET/slumbot/<name>/DONE|FAILED  finished, or stopped on a bug

Connection errors and outages only pause the run (it retries every OUTAGE_WAIT_S without
exiting, so they never count as failed VM boots). Engine/translation errors stop it:
those are bugs, and retrying them for days would waste Slumbot's goodwill.
"""
from __future__ import annotations

import json
import statistics
from dataclasses import dataclass
from pathlib import Path

from poker_agent.eval_chart import render_slumbot_chart

BIG_BLIND = 100
FIRST_CHUNK = 100  # smoke test: the medium tree has never finished a Slumbot hand
CHUNK = 400  # about 25 minutes; a preemption loses at most this much
OUTAGE_WAIT_S = 20 * 60
PROGRESS_EVERY = 2000
MAX_BUG_ERRORS_PER_CHUNK = 2
BUG_ERRORS = ("ProtocolError", "ValueError", "KeyError", "SlumbotError", "TypeError", "IndexError")


def error_kind(error: str | None) -> str | None:
    """None, "bug" or "transient" for a hand record's error field."""
    if not error:
        return None
    return "bug" if error.split(":", 1)[0].strip() in BUG_ERRORS else "transient"


@dataclass(frozen=True)
class Totals:
    hands: int
    chips: int
    errors: int
    bb_per_100: float
    ci95: float

    def line(self) -> str:
        ci = f" ± {self.ci95:.1f}" if self.hands > 1 else ""
        return f"{self.hands:,} hands: {self.bb_per_100:+.1f}{ci} bb/100 ({self.chips:+,} chips, {self.errors} errors)"


def totals(records: list[dict]) -> Totals:
    wins = [r["winnings"] for r in records if r.get("winnings") is not None]
    errors = sum(1 for r in records if r.get("error"))
    n = len(wins)
    chips = sum(wins)
    bb = chips / BIG_BLIND / n * 100 if n else 0.0
    ci = 1.96 * statistics.stdev(w / BIG_BLIND for w in wins) / n**0.5 * 100 if n > 1 else float("inf")
    return Totals(n, chips, errors, bb, ci)


def read_records(path: Path) -> list[dict]:
    out = []
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            try:
                out.append(json.loads(line))
            except ValueError:
                pass  # a line cut off by a preemption
    return out


def active(store) -> list[str]:
    """Slumbot runs with a target and neither DONE nor FAILED (one recursive listing)."""
    files = {}
    for p in store.objects("slumbot/"):
        parts = p.split("/")
        if len(parts) == 3:
            files.setdefault(parts[1], set()).add(parts[2])
    return sorted(n for n, fs in files.items() if "target" in fs and not fs & {"DONE", "FAILED"})


class SlumbotRun:
    """Plays one snapshot's run until done, a bug, or `interrupt()` (evals waiting)."""

    def __init__(self, store, name: str, local_log: Path, play_chunk, send, sleep, interrupt, send_photo=None):
        self.store, self.name, self.log = store, name, Path(local_log)
        self.play_chunk, self.send, self.sleep, self.interrupt = play_chunk, send, sleep, interrupt
        self.send_photo = send_photo
        self.prefix = f"slumbot/{name}"

    def _notify_chart(self, caption: str, records: list[dict], target: int) -> None:
        if self.send_photo and len(records) >= 2:
            try:
                if self.send_photo(render_slumbot_chart(self.name, records, target),
                                   caption=caption, filename=f"slumbot_{self.name}.png"):
                    return
            except Exception:  # noqa: BLE001 - fall back to text
                pass
        self.send(caption)

    def target(self) -> int:
        return int((self.store.cat(f"{self.prefix}/target") or "0").strip() or 0)

    def restore(self) -> None:
        """The VM's disk keeps the log across preemptions; GCS has it if the disk is new."""
        if not self.log.exists():
            self.log.parent.mkdir(parents=True, exist_ok=True)
            text = self.store.cat(f"{self.prefix}/hands.jsonl")
            self.log.write_text(text or "", encoding="utf-8")

    def upload(self, t: Totals) -> None:
        self.store.write(f"{self.prefix}/hands.jsonl", self.log.read_text(encoding="utf-8"))
        self.store.write(f"{self.prefix}/summary.txt", f"{self.name} vs Slumbot: {t.line()}\n")

    def run(self) -> str:
        """One of: done, failed, interrupted."""
        self.restore()
        t = totals(read_records(self.log))
        if t.hands == 0:
            self.send(f"[slumbot] {self.name}: starting, {self.target():,} hands target "
                      f"(first {FIRST_CHUNK} hands are a smoke test)")
        outage = False
        while True:
            target = self.target()
            if t.hands >= target:
                self.upload(t)
                self.store.write(f"{self.prefix}/DONE", t.line() + "\n")
                self._notify_chart(f"[slumbot] {self.name} finished: {t.line()}", read_records(self.log), target)
                return "done"
            if self.interrupt():
                return "interrupted"
            before = len(read_records(self.log))
            code = self.play_chunk(self.log, min(FIRST_CHUNK if t.hands == 0 else CHUNK, target - t.hands))
            records = read_records(self.log)
            new = records[before:]
            bugs = [r["error"] for r in new if error_kind(r.get("error")) == "bug"]
            played = sum(1 for r in new if r.get("winnings") is not None)
            if len(bugs) > MAX_BUG_ERRORS_PER_CHUNK or (code != 0 and not new):
                reason = "; ".join(bugs[:3]) if bugs else f"play exited {code} without playing"
                self.store.write(f"{self.prefix}/FAILED", reason + "\n")
                self.send(f"[slumbot] {self.name}: stopped on errors that look like bugs: {reason[:500]}")
                return "failed"
            prev_hands, t = t.hands, totals(records)
            self.upload(t)
            if played == 0:
                if not outage:
                    self.send(f"[slumbot] {self.name}: Slumbot unreachable; retrying every "
                              f"{OUTAGE_WAIT_S // 60} min")
                outage = True
                self.sleep(OUTAGE_WAIT_S)
                continue
            if outage:
                self.send(f"[slumbot] {self.name}: Slumbot reachable again")
                outage = False
            if prev_hands == 0:
                self.send(f"[slumbot] {self.name}: smoke test passed: {t.line()}")
            elif t.hands // PROGRESS_EVERY > prev_hands // PROGRESS_EVERY:
                self._notify_chart(f"[slumbot] {self.name}: {t.line()}", records, target)

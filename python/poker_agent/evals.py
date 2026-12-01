"""Snapshot evaluation, shared by the eval VM (cloud_eval) and the laptop listener (auto_eval).

GCS layout (stdlib only; runs on plain python3):
  gs://$BUCKET/snapshots/<name>/checkpoint.bin   snapshot to evaluate
  gs://$BUCKET/evals/<name>/results.txt          written last: the "done" marker
  gs://$BUCKET/evals/<name>/log.txt              full match lines, updated after each match
  gs://$BUCKET/evals/<name>/attempts             boots that started this snapshot
  gs://$BUCKET/evals/<name>/FAILED               gave up after MAX_ATTEMPTS
"""
from __future__ import annotations

import re
import subprocess
from dataclasses import dataclass

MAX_ATTEMPTS = 3


@dataclass(frozen=True)
class Match:
    b: str
    deals: int
    seed: int


def battery(small_spec: str, prev_spec: str | None, first_spec: str | None = None,
            extra_specs: list[str] | str | None = None) -> list[Match]:
    """small-v1 ×2 seeds, the baselines, the previous snapshot ×2, the first snapshot ×2
    (used for the final checkpoint), and optional extra baselines ×2 (250k deals = 500k hands each)."""
    ms = [Match(small_spec, 100_000, 1), Match(small_spec, 100_000, 2),
          Match("checkcall", 10_000, 1), Match("potbet", 10_000, 1), Match("equity", 10_000, 1)]
    for spec in (prev_spec, first_spec):
        if spec:
            ms += [Match(spec, 100_000, 1), Match(spec, 100_000, 2)]
    extras = [extra_specs] if isinstance(extra_specs, str) else list(extra_specs or ())
    for spec in extras:
        if spec:
            ms += [Match(spec, 250_000, 1), Match(spec, 250_000, 2)]
    return ms


def snapshot_names(ls_output: str, bucket: str) -> list[str]:
    """Prefix names from `gcloud storage ls gs://<bucket>/snapshots/` (or evals/), unsorted."""
    heads = (f"gs://{bucket}/snapshots/", f"gs://{bucket}/evals/")
    out = []
    for line in ls_output.split():
        for head in heads:
            if line.startswith(head) and line.endswith("/") and line != head:
                out.append(line[len(head):].strip("/"))
    return out


def snapshot_key(run: str, name: str) -> tuple:
    """Training order: <run> = 1, <run>-N = N, <run>-final last; other names after, by name."""
    if name == run:
        return (0, 1, "")
    if name == f"{run}-final":
        return (1, 0, "")
    m = re.fullmatch(rf"{re.escape(run)}-(\d+)", name)
    return (0, int(m.group(1)), "") if m else (2, 0, name)


def ordered(run: str, names: list[str]) -> list[str]:
    return sorted(set(names), key=lambda n: snapshot_key(run, n))


def next_snapshot_name(run: str, names: list[str]) -> str:
    nums = [snapshot_key(run, n)[1] for n in names if snapshot_key(run, n)[0] == 0]
    return f"{run}-{max(nums, default=0) + 1}"


def previous(run: str, names: list[str], name: str) -> str | None:
    """The snapshot just before `name` in training order."""
    earlier = [n for n in ordered(run, names) if snapshot_key(run, n) < snapshot_key(run, name)]
    return earlier[-1] if earlier else None


class Store:
    """The few gcloud storage calls evaluation needs (stubbed in tests)."""

    def __init__(self, project: str, bucket: str):
        self.project, self.bucket = project, bucket

    def _g(self, *args: str, check: bool = True, input: str | None = None) -> subprocess.CompletedProcess:
        return subprocess.run(["gcloud", *args, f"--project={self.project}"], capture_output=True,
                              text=True, check=check, input=input)

    def ls(self, prefix: str) -> list[str]:
        r = self._g("storage", "ls", f"gs://{self.bucket}/{prefix}", check=False)
        return snapshot_names(r.stdout, self.bucket) if r.returncode == 0 else []

    def objects(self, prefix: str) -> list[str]:
        """Object paths (relative to the bucket) under prefix, recursively."""
        r = self._g("storage", "ls", "-r", f"gs://{self.bucket}/{prefix}", check=False)
        head = f"gs://{self.bucket}/"
        return [l[len(head):] for l in r.stdout.split() if l.startswith(head) and not l.endswith("/")
                and not l.endswith(":")] if r.returncode == 0 else []

    def exists(self, path: str) -> bool:
        return self._g("storage", "ls", f"gs://{self.bucket}/{path}", check=False).returncode == 0

    def cat(self, path: str) -> str | None:
        r = self._g("storage", "cat", f"gs://{self.bucket}/{path}", check=False)
        return r.stdout if r.returncode == 0 else None

    def write(self, path: str, text: str) -> None:
        self._g("storage", "cp", "-", f"gs://{self.bucket}/{path}", input=text)

    def copy(self, src: str, dst: str) -> None:
        """Server-side copy (a download of the live checkpoint can stall mid-overwrite)."""
        self._g("storage", "cp", f"gs://{self.bucket}/{src}", f"gs://{self.bucket}/{dst}")

    def download(self, path: str, local: str) -> None:
        self._g("storage", "cp", f"gs://{self.bucket}/{path}", local)

    def download_dir(self, prefix: str, local_dir: str) -> None:
        self._g("storage", "cp", "-r", f"gs://{self.bucket}/{prefix.rstrip('/')}/*", local_dir)

    def rm(self, prefix: str) -> None:
        self._g("storage", "rm", "-r", f"gs://{self.bucket}/{prefix}", check=False)


def finished(store) -> set[str]:
    """Names with results.txt or FAILED under evals/ (one recursive listing)."""
    return {p.split("/")[1] for p in store.objects("evals/")
            if p.count("/") == 2 and p.rsplit("/", 1)[1] in ("results.txt", "FAILED")}


def pending(store, run: str) -> list[str]:
    """Snapshots with neither results nor a FAILED marker, in training order."""
    done = finished(store)
    return [n for n in ordered(run, store.ls("snapshots/")) if n not in done]


def final_due(store, run: str) -> bool:
    """The run is DONE but its final checkpoint hasn't been evaluated (or given up on) yet."""
    return store.exists(f"runs/{run}/DONE") and f"{run}-final" not in finished(store)


def latest_result(store, run: str) -> tuple[str, str] | None:
    """(name, results.txt) of the most recent snapshot in training order that has results."""
    for n in reversed(ordered(run, store.ls("evals/"))):
        text = store.cat(f"evals/{n}/results.txt")
        if text is not None:
            return n, text
    return None

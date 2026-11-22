import json

from poker_agent.cloud_watch import (CapacityError, ProgressPinger, WatchConfig, load_config, poll_eval, poll_once,
                                     progress_message)

CFG = WatchConfig(project="p", zone="us-central1-a", instance="pk-train", bucket="b", run="r",
                  max_hours=10, price=0.91)


class FakeGcloud:
    def __init__(self, status="RUNNING", files=None, capacity_error=False):
        self._status, self.files, self.capacity_error = status, dict(files or {}), capacity_error
        self.calls = []

    def status(self, instance, zone):
        self.calls.append(("status", instance))
        return self._status

    def start(self, instance, zone):
        self.calls.append(("start", instance))
        if self.capacity_error:
            raise CapacityError("ZONE_RESOURCE_POOL_EXHAUSTED")

    def stop(self, instance, zone):
        self.calls.append(("stop", instance))

    def cat(self, path):
        self.calls.append(("cat", path))
        return self.files.get(path)


def ledger(hours):
    return {"gs://b/runs/r/ledger.json": json.dumps({"used_seconds": hours * 3600, "sessions": 1})}


def test_done_marker_prevents_start():
    gc = FakeGcloud(status="TERMINATED", files={"gs://b/runs/r/DONE": "1.0 hours\n", **ledger(1)})
    assert poll_once(gc, CFG) == "done"
    assert ("start", "pk-train") not in gc.calls


def test_error_marker_prevents_start():
    gc = FakeGcloud(status="TERMINATED", files={"gs://b/runs/r/ERROR": "x"})
    assert poll_once(gc, CFG) == "error"
    assert ("start", "pk-train") not in gc.calls


def test_preempted_instance_is_started():
    for status in ("TERMINATED", "STOPPED"):
        gc = FakeGcloud(status=status, files=ledger(1))
        assert poll_once(gc, CFG) == "started"
        assert ("start", "pk-train") in gc.calls


def test_capacity_error_is_retried_not_raised():
    gc = FakeGcloud(status="TERMINATED", files=ledger(1), capacity_error=True)
    assert poll_once(gc, CFG) == "capacity-retry"


def test_over_cap_running_vm_is_stopped():
    gc = FakeGcloud(status="RUNNING", files=ledger(10.3))
    assert poll_once(gc, CFG) == "stopped-at-cap"
    assert ("stop", "pk-train") in gc.calls


def test_running_under_cap_does_nothing():
    gc = FakeGcloud(status="RUNNING", files=ledger(3))
    assert poll_once(gc, CFG) == "running"
    assert [c[0] for c in gc.calls if c[0] in ("start", "stop")] == []


def test_transitional_states_wait():
    gc = FakeGcloud(status="STOPPING", files=ledger(3))
    assert poll_once(gc, CFG) == "waiting"


def test_never_deletes():
    for status in ("RUNNING", "TERMINATED", "STOPPING"):
        gc = FakeGcloud(status=status, files=ledger(20))
        poll_once(gc, CFG)
        assert all(c[0] in ("status", "start", "stop", "cat") for c in gc.calls)


def test_load_config_reads_infra_env(tmp_path):
    p = tmp_path / "config.env"
    p.write_text("PROJECT=p\nZONE=us-central1-a\nINSTANCE=pk-train\nBUCKET=b\nRUN=r\nMAX_HOURS=110\n"
                 "PRICE=0.91\nMACHINE=c2d-highmem-56\n")
    assert load_config(p) == WatchConfig(project="p", zone="us-central1-a", instance="pk-train",
                                         bucket="b", run="r", max_hours=110, price=0.91)


TRAIN_LOG = ("[checkpoint] iteration 404254246555, elapsed 46074.2 s, 6.38235e+06 it/s, nonfinite 0\n"
             "[checkpoint] iteration 410476243563, elapsed 46975.9 s, 6.39229e+06 it/s, nonfinite 0\n")


def test_progress_message_reports_last_checkpoint_and_budget():
    gc = FakeGcloud(files={**ledger(2), "gs://b/runs/r/train.log": TRAIN_LOG})
    msg = progress_message(gc, CFG, "running")
    assert "[r] running" in msg
    assert "2.0/10 h used, ~$1.82 spent" in msg
    assert "iteration 410,476,243,563, 6.39M it/s, nonfinite 0" in msg


def test_progress_message_without_log():
    assert "no checkpoint" in progress_message(FakeGcloud(files=ledger(0)), CFG, "running")


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t


def test_pinger_sends_at_start_then_every_interval_and_on_final():
    sent, clock = [], Clock()
    pinger = ProgressPinger(sent.append, every_hours=6, clock=clock)
    for t, result in [(0, "running"), (3, "running"), (5.9, "started"), (6, "running"), (7, "done")]:
        clock.t = t * 3600
        pinger.maybe_send(result, lambda r=result: r)
    assert sent == ["running", "running", "done"]


def test_pinger_swallows_send_errors():
    def boom(_):
        raise OSError("network down")
    ProgressPinger(boom, clock=Clock()).maybe_send("running", lambda: "x")


def test_pinger_sends_final_result_once():
    sent, clock = [], Clock()
    pinger = ProgressPinger(sent.append, every_hours=6, clock=clock)
    for result in ("running", "done", "done", "done"):
        pinger.maybe_send(result, lambda r=result: r)
    assert sent == ["running", "done"]


class EvalStore:
    def __init__(self, files):
        self.files = set(files)

    def ls(self, prefix):
        return sorted({p[len(prefix):].split("/")[0] for p in self.files if p.startswith(prefix)})

    def objects(self, prefix):
        return [p for p in self.files if p.startswith(prefix)]

    def exists(self, path):
        return path in self.files


ECFG = WatchConfig(project="p", zone="z", instance="pk-train", bucket="b", run="r", max_hours=10, price=1,
                   eval_instance="pk-eval")


def test_poll_eval_starts_stopped_vm_when_snapshot_pending():
    gc = FakeGcloud(status="TERMINATED")
    assert poll_eval(gc, EvalStore({"snapshots/r-2/checkpoint.bin"}), ECFG) == "started"
    assert ("start", "pk-eval") in gc.calls


def test_poll_eval_busy_idle_and_off():
    st = EvalStore({"snapshots/r-2/checkpoint.bin"})
    assert poll_eval(FakeGcloud(status="RUNNING"), st, ECFG) == "busy"
    done = EvalStore({"snapshots/r-2/checkpoint.bin", "evals/r-2/results.txt"})
    gc = FakeGcloud(status="TERMINATED")
    assert poll_eval(gc, done, ECFG) == "idle" and ("start", "pk-eval") not in gc.calls
    assert poll_eval(gc, st, CFG) == "off"


def test_poll_eval_starts_for_final_after_done():
    st = EvalStore({"runs/r/DONE", "evals/r-2/results.txt", "snapshots/r-2/checkpoint.bin"})
    assert poll_eval(FakeGcloud(status="TERMINATED"), st, ECFG) == "started"


def test_poll_eval_respects_vm_failed_marker():
    gc = FakeGcloud(status="TERMINATED")
    st = EvalStore({"snapshots/r-2/checkpoint.bin", "evals/_vm/FAILED"})
    assert poll_eval(gc, st, ECFG) == "vm-failed" and ("start", "pk-eval") not in gc.calls


def test_poll_eval_starts_vm_for_unfinished_slumbot_run():
    st = EvalStore({"slumbot/r-6/target", "slumbot/r-6/hands.jsonl"})
    assert poll_eval(FakeGcloud(status="TERMINATED"), st, ECFG) == "started"
    st_done = EvalStore({"slumbot/r-6/target", "slumbot/r-6/DONE"})
    assert poll_eval(FakeGcloud(status="TERMINATED"), st_done, ECFG) == "idle"

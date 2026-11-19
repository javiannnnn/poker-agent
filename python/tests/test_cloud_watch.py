import json

from poker_agent.cloud_watch import CapacityError, WatchConfig, load_config, poll_once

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

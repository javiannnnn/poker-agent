import os
import signal
import threading
import time

import pytest

from poker_agent import cloud_run
from poker_agent.cloud_run import Ledger, RunConfig, load_config, remaining_minutes, run


class FakeClock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t


class FakeProc:
    """Exits with `code` at time `exit_at`; runs `events[t]` callbacks as time passes."""

    def __init__(self, clock, exit_at, code=0, events=None):
        self.clock, self.exit_at, self.code = clock, exit_at, code
        self.events = dict(events or {})
        self.signals = []

    def fire(self):
        for t in sorted(list(self.events)):
            if t <= self.clock.t:
                self.events.pop(t)()

    def poll(self):
        self.fire()
        return self.code if self.clock.t >= self.exit_at else None

    def send_signal(self, sig):
        self.signals.append(sig)
        self.exit_at = self.clock.t

    def wait(self, timeout=None):
        return self.code


class Harness:
    def __init__(self, tmp_path, max_hours=2.0, proc_factory=None, stop_at=None):
        self.clock = FakeClock()
        self.uploads = []
        self.spawned = []
        self.cfg = RunConfig(train_cmd=["pk_train", "--name", "x"], out_dir=tmp_path,
                             gcs_prefix="gs://b/runs/r", max_hours=max_hours, flush_interval=60, poll=10)
        self.proc_factory = proc_factory or (lambda clock: FakeProc(clock, exit_at=100))
        self.stop_at = stop_at
        self.ledger_writes = 0

    def spawn(self, cmd, log_path):
        self.spawned.append(cmd)
        self.proc = self.proc_factory(self.clock)
        return self.proc

    def upload(self, local, remote):
        self.uploads.append(remote.rsplit("/", 1)[1])

    def sleep(self, s):
        self.clock.t += s

    def stop_requested(self):
        return self.stop_at is not None and self.clock.t >= self.stop_at

    def go(self):
        return run(self.cfg, spawn=self.spawn, upload=self.upload, clock=self.clock, sleep=self.sleep,
                   stop_requested=self.stop_requested)


def touch(path, t):
    path.write_bytes(b"x")
    os.utime(path, ns=(int(t * 1e9) + 1, int(t * 1e9) + 1))


def test_first_session_runs_without_resume_and_with_full_minutes(tmp_path):
    h = Harness(tmp_path)
    h.go()
    cmd = h.spawned[0]
    assert cmd[-2:] == ["--minutes", "120.00"]
    assert "--resume" not in cmd


def test_resume_passes_remaining_minutes(tmp_path):
    led = Ledger(tmp_path / "ledger.json")
    led.start_session(60)
    led.add(1.5 * 3600)
    touch(tmp_path / "checkpoint.bin", 1)
    h = Harness(tmp_path)
    h.go()
    cmd = h.spawned[0]
    assert "--resume" in cmd
    assert cmd[cmd.index("--minutes") + 1] == "29.00"


def test_exhausted_budget_never_spawns_and_uploads_done(tmp_path):
    led = Ledger(tmp_path / "ledger.json")
    led.start_session(60)
    led.add(2 * 3600)
    h = Harness(tmp_path)
    assert h.go() == "budget"
    assert h.spawned == []
    assert "DONE" in h.uploads


def test_checkpoint_change_triggers_upload(tmp_path):
    ck = tmp_path / "checkpoint.bin"
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=100, events={15: lambda: touch(ck, 15),
                                                                                    45: lambda: touch(ck, 45)}))
    h.go()
    assert h.uploads.count("checkpoint.bin") == 3  # two changes + final


def test_ledger_flushes_every_interval_while_running(tmp_path, monkeypatch):
    writes = []
    real_add = Ledger.add
    monkeypatch.setattr(Ledger, "add", lambda self, s: (writes.append(s), real_add(self, s)))
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=200))
    h.go()
    assert len(writes) >= 3
    assert Ledger(tmp_path / "ledger.json").used_seconds() == pytest.approx(200)


def test_sigterm_is_forwarded_and_returns_signal(tmp_path):
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=10_000), stop_at=30)
    assert h.go() == "signal"
    assert h.proc.signals == [signal.SIGTERM]
    assert Ledger(tmp_path / "ledger.json").used_seconds() == pytest.approx(30)


def test_child_exit_at_budget_returns_budget_and_uploads_done(tmp_path):
    h = Harness(tmp_path, max_hours=100 / 3600, proc_factory=lambda c: FakeProc(c, exit_at=100))
    assert h.go() == "budget"
    assert "DONE" in h.uploads


def test_early_clean_exit_returns_done(tmp_path):
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=100))
    assert h.go() == "done"
    assert "DONE" in h.uploads


def test_crash_uploads_error_not_done(tmp_path):
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=50, code=1))
    assert h.go() == "error"
    assert "ERROR" in h.uploads and "DONE" not in h.uploads


def test_ledger_write_is_atomic(tmp_path, monkeypatch):
    led = Ledger(tmp_path / "ledger.json")
    led.start_session(60)
    led.add(100)

    def boom(*a):
        raise OSError("crash before rename")

    monkeypatch.setattr(cloud_run.os, "replace", boom)
    with pytest.raises(OSError):
        led.add(50)
    monkeypatch.undo()
    assert Ledger(tmp_path / "ledger.json").used_seconds() == pytest.approx(100)


def test_first_session_adds_no_allowance_later_ones_do(tmp_path):
    led = Ledger(tmp_path / "ledger.json")
    led.start_session(60)
    assert led.used_seconds() == 0
    led.start_session(60)
    assert led.used_seconds() == 60
    assert remaining_minutes(led, 1.0) == pytest.approx(59)


def test_sigterm_is_not_blocked_by_slow_periodic_upload(tmp_path):
    import threading
    ck = tmp_path / "checkpoint.bin"
    release = threading.Event()
    upload_started = threading.Event()

    def slow_upload(local, remote):
        if remote.endswith("checkpoint.bin") and not upload_started.is_set():
            upload_started.set()
            release.wait(timeout=5.0)

    h = Harness(
        tmp_path,
        proc_factory=lambda c: FakeProc(c, exit_at=10_000, events={10: lambda: touch(ck, 10)}),
        stop_at=20,
    )
    h.upload = slow_upload
    assert h.go() == "signal"
    assert h.proc.signals == [signal.SIGTERM]
    release.set()


def test_sigterm_timeout_kills_child_and_flushes_ledger(tmp_path):
    class HangingProc(FakeProc):
        def __init__(self, clock):
            super().__init__(clock, exit_at=10_000)
            self.killed = False

        def send_signal(self, sig):
            self.signals.append(sig)

        def wait(self, timeout=None):
            if timeout is not None and not self.killed:
                raise cloud_run.subprocess.TimeoutExpired(cmd=["pk_train"], timeout=timeout)
            return -9

        def kill(self):
            self.killed = True

    h = Harness(tmp_path, proc_factory=lambda c: HangingProc(c), stop_at=30)
    assert h.go() == "signal"
    assert h.proc.killed
    assert Ledger(tmp_path / "ledger.json").used_seconds() == pytest.approx(30)
    assert "ledger.json" in h.uploads


def test_sigterm_uploads_ledger_and_log_first_and_skips_stale_ckpt(tmp_path):
    ck = tmp_path / "checkpoint.bin"
    touch(ck, 5)
    h = Harness(tmp_path, proc_factory=lambda c: FakeProc(c, exit_at=10_000), stop_at=30)
    assert h.go() == "signal"
    # checkpoint.bin mtime did not change during the run, so SIGTERM skips redundant 20GB re-upload
    # and prioritizes ledger.json + train.log.
    assert h.uploads[0] == "ledger.json"
    assert "checkpoint.bin" not in h.uploads


def test_sigterm_wakes_stop_event_sleep_immediately(tmp_path):
    cfg = RunConfig(
        train_cmd=["pk_train"],
        out_dir=tmp_path,
        gcs_prefix="gs://b/r",
        max_hours=10.0,
        flush_interval=9999.0,
        poll=60.0,
    )
    stop_event = threading.Event()
    proc = FakeProc(FakeClock(), exit_at=9999.0)
    t = threading.Timer(0.05, stop_event.set)
    t.start()
    t0 = time.monotonic()
    try:
        res = run(
            cfg,
            spawn=lambda *_: proc,
            upload=lambda *_: True,
            clock=time.monotonic,
            sleep=stop_event.wait,
            stop_requested=stop_event.is_set,
        )
    finally:
        t.cancel()
    assert res == "signal"
    assert (time.monotonic() - t0) < 1.0
    assert proc.signals == [signal.SIGTERM]


def test_load_config_parses_env_file(tmp_path):
    p = tmp_path / "run.env"
    p.write_text('# comment\nTRAIN_CMD="pk_train --name r --threads 56"\nOUT_DIR=/data/r\n'
                 "GCS_PREFIX=gs://b/runs/r\nMAX_HOURS=110\n")
    cfg = load_config(p)
    assert cfg.train_cmd == ["pk_train", "--name", "r", "--threads", "56"]
    assert str(cfg.out_dir) == "/data/r" and cfg.gcs_prefix == "gs://b/runs/r" and cfg.max_hours == 110

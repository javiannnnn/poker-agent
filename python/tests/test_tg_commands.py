import threading

from poker_agent.evals import next_snapshot_name
from poker_agent.tg_commands import HELP, Commands, listen, skip_backlog


def msg(text, chat=42, update_id=1):
    return {"update_id": update_id, "message": {"chat": {"id": chat}, "text": text}}


def make(snapshots=("snap-1",)):
    requests = []
    cmds = Commands("42", status=lambda: "STATUS",
                    request=lambda n: requests.append(n) or f"req {n}", snapshots=lambda: list(snapshots))
    return cmds, requests


def test_ignores_other_chats():
    cmds, requests = make()
    assert cmds.handle(msg("/eval", chat=7)) is None
    assert cmds.handle(msg("/status", chat=7)) is None
    assert requests == []


def test_status_help_and_unknown():
    cmds, _ = make()
    assert cmds.handle(msg("/status")) == "STATUS"
    assert cmds.handle(msg("/status@javianclaudeupdatebot")) == "STATUS"
    assert cmds.handle(msg("/help")) == HELP
    assert cmds.handle(msg("hello")) == HELP


def test_eval_now_and_named():
    cmds, requests = make()
    cmds.handle(msg("/eval"))
    cmds.handle(msg("/eval now"))
    cmds.handle(msg("/eval snap-1"))
    assert requests == [None, None, "snap-1"]


def test_eval_rejects_bad_or_unknown_names():
    cmds, requests = make()
    assert "invalid" in cmds.handle(msg("/eval ../etc"))
    assert "no snapshot" in cmds.handle(msg("/eval other"))
    assert requests == []


def test_next_snapshot_name():
    assert next_snapshot_name("r", []) == "r-1"
    assert next_snapshot_name("r", ["r", "r-2", "r-3", "r-final", "x-9"]) == "r-4"


class FakeTg:
    def __init__(self, batches, backlog=()):
        self.batches, self.backlog, self.sent, self.offsets = list(batches), list(backlog), [], []
        self.stop = threading.Event()

    def get_updates(self, offset, wait=30):
        if offset == -1:
            return self.backlog
        self.offsets.append(offset)
        if not self.batches:
            self.stop.set()
            return []
        b = self.batches.pop(0)
        if isinstance(b, Exception):
            raise b
        return b

    def set_commands(self, commands):
        pass

    def send(self, text):
        self.sent.append(text)


def test_skip_backlog():
    assert skip_backlog(FakeTg([], backlog=[msg("/eval", update_id=9)])) == 10
    assert skip_backlog(FakeTg([])) is None


def test_listen_skips_backlog_advances_offset_and_survives_errors():
    cmds, requests = make()
    tg = FakeTg([OSError("down"), [msg("/status", update_id=10)], [msg("/eval", update_id=11)]],
                backlog=[msg("/eval", update_id=9)])
    listen(tg, cmds, stop=tg.stop, sleep=lambda s: None)
    assert tg.offsets[:4] == [10, 10, 11, 12]
    assert tg.sent == ["STATUS", "req None"]
    assert requests == [None]  # the backlog /eval was not replayed


def test_slumbot_command_parses_name_and_hands():
    calls = []
    cmds = Commands("42", lambda: "", lambda n: "", lambda: ["snap-1"],
                    slumbot=lambda n, h: calls.append((n, h)) or "ok")
    assert cmds.handle(msg("/slumbot")) == "ok"
    assert cmds.handle(msg("/slumbot snap-1 5000")) == "ok"
    assert "unknown" in cmds.handle(msg("/slumbot nope"))
    assert "between" in cmds.handle(msg("/slumbot 10"))
    assert calls == [(None, 20_000), ("snap-1", 5000)]


def test_slumboteval_command_defaults_and_args():
    calls = []
    cmds = Commands("42", lambda: "", lambda n: "", lambda: ["snap-1"],
                    slumbot_eval=lambda h, s: calls.append((h, s)) or "queued")
    assert cmds.handle(msg("/slumboteval")) == "queued"
    assert cmds.handle(msg("/slumboteval 10000")) == "queued"
    assert cmds.handle(msg("/slumboteval 5000 blueprint")) == "queued"
    assert "bad argument" in cmds.handle(msg("/slumboteval bogus"))
    assert "between" in cmds.handle(msg("/slumboteval 50"))
    assert calls == [(20_000, True), (10_000, True), (5000, False)]


def test_listener_status_includes_train_and_eval_vm(tmp_path):
    from poker_agent.auto_eval import Listener

    cfg = tmp_path / "config.env"
    cfg.write_text(
        "PROJECT=p\nZONE=us-central1-a\nINSTANCE=pk-train\nEVAL_INSTANCE=pk-eval\n"
        "BUCKET=b\nRUN=r\nMAX_HOURS=10\nPRICE=0.70\n"
    )

    class FakeGc:
        def status(self, instance, zone):
            return {"pk-train": "RUNNING", "pk-eval": "TERMINATED"}.get(instance)

        def cat(self, url):
            if url.endswith("ledger.json"):
                return '{"used_seconds": 3600}'
            return None

    class FakeStore:
        def ls(self, prefix):
            return []

        def objects(self, prefix):
            return []

    lst = Listener(str(cfg))
    lst.gc = FakeGc()
    lst.store = FakeStore()
    out = lst.status()
    assert "train VM: RUNNING" in out
    assert "eval VM: TERMINATED" in out

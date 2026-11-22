import json

from poker_agent.slumbot_eval import (CHUNK, FIRST_CHUNK, SlumbotRun, active, error_kind, read_records,
                                      totals)
from test_evals import FakeStore


def rec(w=None, err=None):
    return {"winnings": w, "error": err}


def test_error_kind():
    assert error_kind(None) is None
    assert error_kind("TransientHTTPError: reset") == "transient"
    assert error_kind("ConnectionError: x") == "transient"
    assert error_kind("ProtocolError: seat mismatch") == "bug"
    assert error_kind("SlumbotError: illegal bet") == "bug"


def test_totals():
    t = totals([rec(100), rec(-50), rec(err="TransientHTTPError: x"), rec(250)])
    assert (t.hands, t.chips, t.errors) == (3, 300, 1)
    assert abs(t.bb_per_100 - 100.0) < 1e-9 and t.ci95 > 0


def test_read_records_skips_truncated_line(tmp_path):
    p = tmp_path / "h.jsonl"
    p.write_text(json.dumps(rec(5)) + "\n" + '{"winnings": 1', encoding="utf-8")
    assert read_records(p) == [rec(5)]


def test_active_runs():
    st = FakeStore({"slumbot/a/target": "10", "slumbot/b/target": "10", "slumbot/b/DONE": "",
                    "slumbot/c/hands.jsonl": "", "slumbot/d/target": "1", "slumbot/d/FAILED": ""})
    assert active(st) == ["a"]


class Player:
    """Appends scripted chunks of records to the log, like poker_agent.play."""

    def __init__(self, chunks):
        self.chunks, self.sizes = list(chunks), []

    def __call__(self, log, hands):
        self.sizes.append(hands)
        chunk = self.chunks.pop(0) if self.chunks else [rec(100)] * hands
        with open(log, "a", encoding="utf-8") as f:
            for r in chunk:
                f.write(json.dumps(r) + "\n")
        return 0


def make(tmp_path, st, player, interrupt=lambda: False):
    sent, slept = [], []
    run = SlumbotRun(st, "s", tmp_path / "s.jsonl", player, sent.append, slept.append, interrupt)
    return run, sent, slept


def test_plays_smoke_then_chunks_until_target(tmp_path):
    st = FakeStore({"slumbot/s/target": "1000"})
    run, sent, _ = make(tmp_path, st, player := Player([]))
    assert run.run() == "done"
    assert player.sizes == [FIRST_CHUNK, CHUNK, CHUNK, 1000 - FIRST_CHUNK - 2 * CHUNK]
    assert "slumbot/s/DONE" in st.files and "1,000 hands" in st.files["slumbot/s/summary.txt"]
    assert any("smoke test passed" in m for m in sent) and "finished" in sent[-1]


def test_bug_errors_stop_the_run(tmp_path):
    st = FakeStore({"slumbot/s/target": "1000"})
    bad = [rec(err="ProtocolError: seat mismatch")] * 3 + [rec(100)] * 97
    run, sent, _ = make(tmp_path, st, Player([bad]))
    assert run.run() == "failed"
    assert "slumbot/s/FAILED" in st.files and "bugs" in sent[-1]


def test_outage_waits_and_resumes_without_failing(tmp_path):
    st = FakeStore({"slumbot/s/target": "150"})
    down = [rec(err="TransientHTTPError: reset")] * 5
    run, sent, slept = make(tmp_path, st, Player([down, down, [rec(10)] * 100]))
    assert run.run() == "done"
    assert len(slept) == 2
    assert sum("unreachable" in m for m in sent) == 1 and any("reachable again" in m for m in sent)


def test_interrupt_returns_and_resume_continues_from_disk(tmp_path):
    st = FakeStore({"slumbot/s/target": "500"})
    calls = []
    run, _, _ = make(tmp_path, st, Player([]), interrupt=lambda: calls.append(1) or len(calls) > 1)
    assert run.run() == "interrupted"
    assert totals(read_records(tmp_path / "s.jsonl")).hands == FIRST_CHUNK
    run2, _, _ = make(tmp_path, st, player := Player([]))
    assert run2.run() == "done" and player.sizes == [CHUNK]


def test_restore_from_gcs_when_disk_is_new(tmp_path):
    log = "".join(json.dumps(rec(1)) + "\n" for _ in range(200))
    st = FakeStore({"slumbot/s/target": "300", "slumbot/s/hands.jsonl": log})
    run, _, _ = make(tmp_path, st, player := Player([]))
    assert run.run() == "done" and player.sizes == [100]

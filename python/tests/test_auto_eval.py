from poker_agent.auto_eval import SMALL_V1, State, battery, snapshot_names

LS = """gs://b/snapshots/:
gs://b/snapshots/medium1000-v1-3/
gs://b/snapshots/medium1000-v1/
gs://b/snapshots/medium1000-v1-2/
"""


def test_snapshot_names_sorted_without_parent():
    assert snapshot_names(LS, "b") == ["medium1000-v1", "medium1000-v1-2", "medium1000-v1-3"]


def test_battery_without_and_with_previous_snapshot():
    base = battery(None)
    assert [(m.b, m.deals, m.seed) for m in base[:2]] == [(SMALL_V1, 100_000, 1), (SMALL_V1, 100_000, 2)]
    assert [m.b for m in base[2:]] == ["checkcall", "potbet", "equity"]
    with_prev = battery("blueprint:prev")
    assert [(m.b, m.seed) for m in with_prev[5:]] == [("blueprint:prev", 1), ("blueprint:prev", 2)]


def test_state_persists(tmp_path):
    path = tmp_path / "s.json"
    State(path).add("a")
    s = State(path)
    s.add("b")
    assert State(path).evaluated == ["a", "b"]

from pathlib import Path

from poker_agent.cloud_eval import CloudEval, MatchSession, detailed_analysis
from poker_agent.evals import (MAX_ATTEMPTS, Match, battery, final_due, latest_result, next_snapshot_name, ordered,
                               pending, previous, snapshot_names)

RUN = "r"


class FakeStore:
    def __init__(self, files=()):
        self.files = {f: "" for f in files} if not isinstance(files, dict) else dict(files)
        self.downloads, self.copies = [], []

    def _names(self, prefix):
        return {p[len(prefix):].split("/")[0] for p in self.files if p.startswith(prefix)}

    def ls(self, prefix):
        return sorted(self._names(prefix))

    def objects(self, prefix):
        return [p for p in self.files if p.startswith(prefix)]

    def exists(self, path):
        return path in self.files

    def cat(self, path):
        return self.files.get(path)

    def write(self, path, text):
        self.files[path] = text

    def copy(self, src, dst):
        self.copies.append((src, dst))
        self.files[dst] = self.files.get(src, "")

    def download(self, path, local):
        self.downloads.append(path)
        Path(local).write_text("x")

    def rm(self, prefix):
        for p in [p for p in self.files if p.startswith(prefix)]:
            del self.files[p]


def snaps(*names):
    return {f"snapshots/{n}/checkpoint.bin": "" for n in names}


def test_training_order_handles_numbers_and_final():
    names = ["r-10", "r-final", "r", "r-2", "other"]
    assert ordered(RUN, names) == ["r", "r-2", "r-10", "r-final", "other"]
    assert previous(RUN, names, "r-10") == "r-2"
    assert previous(RUN, names, "r-final") == "r-10"
    assert previous(RUN, names, "r") is None
    assert next_snapshot_name(RUN, names) == "r-11"
    assert next_snapshot_name(RUN, []) == "r-1"


def test_snapshot_names_parses_ls():
    ls = "gs://b/snapshots/:\ngs://b/snapshots/r/\ngs://b/snapshots/r-2/\n"
    assert sorted(snapshot_names(ls, "b")) == ["r", "r-2"]


def test_battery_sizes():
    assert len(battery("s", None)) == 5
    assert len(battery("s", "p")) == 7
    b = battery("s", "p", "f")
    assert [(m.b, m.seed) for m in b[-2:]] == [("f", 1), ("f", 2)]
    b2 = battery("s", "p", "f", ["e1", "e2"])
    assert len(b2) == 13
    assert [(m.b, m.deals, m.seed) for m in b2[-4:]] == [("e1", 250_000, 1), ("e1", 250_000, 2), ("e2", 250_000, 1), ("e2", 250_000, 2)]


def test_pending_skips_results_and_failed():
    st = FakeStore({**snaps("r", "r-2", "r-3"), "evals/r/results.txt": "x", "evals/r-2/FAILED": "x",
                    "evals/r-3/attempts": "1"})
    assert pending(st, RUN) == ["r-3"]


def test_final_due_only_after_done_until_evaluated():
    st = FakeStore(snaps("r"))
    assert not final_due(st, RUN)
    st.write("runs/r/DONE", "x")
    assert final_due(st, RUN)
    st.write("evals/r-final/results.txt", "x")
    assert not final_due(st, RUN)


def test_latest_result_in_training_order():
    st = FakeStore({"evals/r-2/results.txt": "two", "evals/r-10/results.txt": "ten", "evals/r-11/attempts": "1"})
    assert latest_result(st, RUN) == ("r-10", "ten")


def make_eval(tmp_path, st, played):
    def play(a, m):
        played.append((a, m.b, m.seed))
        return f"{a} vs {m.b}: +1.00 ± 2.00 bb/100"
    sent = []
    return CloudEval(st, RUN, tmp_path, "medium1000", "medium", sent.append, play), sent


def test_run_all_evaluates_pending_against_previous(tmp_path):
    st = FakeStore({**snaps("r", "r-2"), "evals/r/results.txt": "x"})
    job, sent = make_eval(tmp_path, st, played := [])
    assert job.run_all() == 1
    assert len(played) == 7 and played[-1][1] == job.spec("r")
    assert "evals/r-2/results.txt" in st.files
    assert st.downloads == ["snapshots/r-2/checkpoint.bin", "snapshots/r/checkpoint.bin"]
    assert "finished" in sent[-1]


def test_final_is_snapshotted_and_also_played_against_first(tmp_path):
    st = FakeStore({**snaps("r", "r-2"), "evals/r/results.txt": "x", "evals/r-2/results.txt": "x",
                    "runs/r/DONE": "x", "runs/r/checkpoint.bin": "ck"})
    job, _ = make_eval(tmp_path, st, played := [])
    assert job.run_all() == 1
    assert ("runs/r/checkpoint.bin", "snapshots/r-final/checkpoint.bin") in st.copies
    opponents = [b for _, b, _ in played]
    assert opponents.count(job.spec("r-2")) == 2 and opponents.count(job.spec("r")) == 2
    assert not final_due(st, RUN)


def test_gives_up_after_max_attempts(tmp_path):
    st = FakeStore({**snaps("r"), "evals/r/attempts": f"{MAX_ATTEMPTS}\n"})
    job, sent = make_eval(tmp_path, st, played := [])
    assert job.run_all() == 0
    assert played == [] and "evals/r/FAILED" in st.files and "FAILED" in sent[-1]
    assert pending(st, RUN) == []


def test_attempt_counter_increments(tmp_path):
    st = FakeStore(snaps("r"))
    job, _ = make_eval(tmp_path, st, [])
    job.run_all()
    assert st.files["evals/r/attempts"].strip() == "1"


def test_prune_keeps_only_needed(tmp_path):
    for n in ("r", "r-2", "r-3", "small-v1"):
        (tmp_path / "blueprints" / n).mkdir(parents=True)
    job, _ = make_eval(tmp_path, FakeStore(), [])
    job.prune({"r-3", "r-2"})
    assert sorted(p.name for p in (tmp_path / "blueprints").iterdir()) == ["r-2", "r-3", "small-v1"]


def test_run_all_plays_slumbot_after_evals_and_keeps_its_bot(tmp_path):
    st = FakeStore({**snaps("r", "r-2"), "evals/r/results.txt": "x", "slumbot/r/target": "100"})
    played, slumbot = [], []

    def play(a, m):
        played.append(m)
        return "x vs y: +0.00 ± 1.00 bb/100"

    def play_slumbot(env, log, hands):
        slumbot.append((env["PK_BLUEPRINT_DIR"], hands))
        with open(log, "a") as f:
            f.write('{"winnings": 100, "error": null}\n' * hands)
        return 0

    job = CloudEval(st, RUN, tmp_path, "medium1000", "medium", lambda m: None, play, play_slumbot,
                    sleep=lambda s: None)
    assert job.run_all() == 1
    assert len(played) == 7 and slumbot == [(str(tmp_path / "blueprints" / "r"), 100)]
    assert "slumbot/r/DONE" in st.files


def test_search_run_plays_its_snapshot_with_the_search_bot(tmp_path):
    st = FakeStore({**snaps("r"), "evals/r/results.txt": "x", "slumbot/r-search/target": "100"})
    seen = []

    def play_slumbot(env, log, hands):
        seen.append((env["PK_BLUEPRINT_DIR"], env["PK_SLUMBOT_BOT"]))
        with open(log, "a") as f:
            f.write('{"winnings": 100, "error": null}\n' * hands)
        return 0

    job = CloudEval(st, RUN, tmp_path, "medium1000", "medium", lambda m: None, lambda a, m: "x",
                    play_slumbot, sleep=lambda s: None)
    job.run_all()
    assert seen == [(str(tmp_path / "blueprints" / "r"), "search")]
    assert "slumbot/r-search/DONE" in st.files
    job.prune(set())
    assert not (tmp_path / "blueprints" / "r-search").exists()


def test_evaluate_resumes_from_partial_log(tmp_path):
    st = FakeStore({
        **snaps("r"),
        "evals/r/attempts": "2\n",
        "evals/r/log.txt": "seed 1: cached1\nseed 2: cached2\n",
    })
    job, _ = make_eval(tmp_path, st, played := [])
    assert job.run_all() == 1
    assert len(played) == 3  # 5 total matches minus 2 already in log.txt
    assert st.files["evals/r/attempts"].strip() == "1"
    res = st.files["evals/r/results.txt"].splitlines()
    assert len(res) == 5
    assert res[:2] == ["seed 1: cached1", "seed 2: cached2"]


def test_custom_opponents_search_series_writes_separate_prefix(tmp_path):
    existing = {f"evals/v2-{i}/results.txt": f"blueprint-{i}" for i in range(1, 6)}
    st = FakeStore({**snaps("v2-1", "v2-2", "v2-3", "v2-4", "v2-5", "v2-6"), **existing})
    played, sent = [], []

    def play(a, m):
        played.append((a, m.b, m.deals, m.seed))
        opp = Path(m.b.split(":", 1)[1].split("@", 1)[0]).name
        idx = int(opp.rsplit("-", 1)[1])
        bb = 8.0 - idx * 1.5
        return f"{a} vs {m.b}: {bb:+.2f} ± 2.00 bb/100 over {2 * m.deals} hands ({int(bb * 1000):+d} chips)"

    job = CloudEval(
        st, "v2", tmp_path, "large8k6k2k", "large_lean", sent.append, play,
        search=True,
        opponents=["v2-1", "v2-2", "v2-3", "v2-4", "v2-5"],
        deals=50_000,
        seeds=[1],
        out_suffix="-search",
    )
    assert job.run_all() == 1
    assert len(played) == 5
    assert all(a.startswith("search:") and b.startswith("search:") for a, b, _, _ in played)
    assert [(Path(b.split(":", 1)[1].split("@", 1)[0]).name, d, s) for _, b, d, s in played] == [
        (f"v2-{i}", 50_000, 1) for i in range(1, 6)
    ]
    assert "evals/v2-6-search/log.txt" in st.files
    assert "evals/v2-6-search/results.txt" in st.files
    assert "evals/v2-6-search/analysis.txt" in st.files
    assert "evals/v2-6/results.txt" in st.files
    for i in range(1, 6):
        assert st.files[f"evals/v2-{i}/results.txt"] == f"blueprint-{i}"
    assert "natural-language analysis" in st.files["evals/v2-6-search/analysis.txt"]
    assert "Series progression:" in st.files["evals/v2-6-search/analysis.txt"]


def test_custom_opponents_resumes_from_search_log_and_resets_attempts(tmp_path):
    existing = {f"evals/v2-{i}/results.txt": f"blueprint-{i}" for i in range(1, 6)}
    st = FakeStore({
        **snaps("v2-1", "v2-2", "v2-3", "v2-4", "v2-5", "v2-6"),
        **existing,
        "evals/v2-6-search/attempts": "2\n",
        "evals/v2-6-search/log.txt": (
            "seed 1: search:v2-6 vs search:v2-1: +6.50 ± 2.10 bb/100 over 100000 hands (+6500 chips)\n"
        ),
    })
    played = []

    def play(a, m):
        played.append(m.b)
        return f"{a} vs {m.b}: +1.00 ± 2.00 bb/100 over {2 * m.deals} hands (+1000 chips)"

    job = CloudEval(
        st, "v2", tmp_path, "large8k6k2k", "large_lean", lambda _: None, play,
        search=True,
        opponents=["v2-1", "v2-2", "v2-3", "v2-4", "v2-5"],
        deals=50_000,
        seeds=[1],
        out_suffix="-search",
    )
    assert job.run_all() == 1
    assert len(played) == 4
    assert st.files["evals/v2-6-search/attempts"].strip() == "1"
    assert len(st.files["evals/v2-6-search/results.txt"].splitlines()) == 5


def test_detailed_analysis_reports_significance_and_progression():
    body = "\n".join([
        "seed 1: search:large-lean-v2-6 vs search:large-lean-v2-1: +6.40 ± 2.50 bb/100 over 100000 hands (+6400 chips)",
        "seed 1: search:large-lean-v2-6 vs search:large-lean-v2-5: +1.10 ± 2.40 bb/100 over 100000 hands (+1100 chips)",
    ])
    out = detailed_analysis("large-lean-v2-6-search", body)
    assert "statistically significant win" in out
    assert "within noise" in out
    assert "100,000 hands" in out
    assert "Series progression:" in out


def test_match_session_caches_bot_a_across_opponents():
    loaded = []
    played = []

    def make_bot_fn(spec):
        loaded.append(spec)
        return f"bot({spec})"

    def play_fn(a, b, deals, seed, threads=0):
        played.append((a, b, deals, seed, threads))
        return type("Res", (), {"deals": deals, "a_chips": 1200, "bb_per_100": 1.2, "ci95": 2.0})()

    session = MatchSession(make_bot_fn=make_bot_fn, play_fn=play_fn)
    out1 = session("search:v2-6", Match("search:v2-1", 50_000, 1))
    out2 = session("search:v2-6", Match("search:v2-2", 50_000, 1))
    assert loaded == ["search:v2-6", "search:v2-1", "search:v2-2"]
    assert played == [
        ("bot(search:v2-6)", "bot(search:v2-1)", 50_000, 1, 0),
        ("bot(search:v2-6)", "bot(search:v2-2)", 50_000, 1, 0),
    ]
    assert out1 == "search:v2-6 vs search:v2-1: +1.20 ± 2.00 bb/100 over 100000 hands (+1200 chips)"
    assert out2 == "search:v2-6 vs search:v2-2: +1.20 ± 2.00 bb/100 over 100000 hands (+1200 chips)"

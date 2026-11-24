import subprocess

import pytest

from poker_agent import _pk, lbr
from poker_agent.bots import BlueprintBot, CheckCallBot, PotBetBot
from poker_agent.lbr import FixedOpponent, LbrConfig, PolicyOpponent

from test_blueprint_bot import BUILD, write_fake_abstraction

CFG = LbrConfig()  # fcpa, rounds 3-4


def uniform(hole, board):
    return lbr.masked([1.0] * len(lbr.COMBOS), hole + board)


def state(actions: str):
    return _pk.parse_action_string(actions)


class AlwaysFolds:
    """Folds to any bet, for every combo."""

    def range_probs(self, st, board, token):
        used = set(board)
        return [0.0 if a in used or b in used else (1.0 if token == "f" else 0.0) for a, b in lbr.COMBOS]


@pytest.fixture(scope="module")
def blueprint(tmp_path_factory):
    root = tmp_path_factory.mktemp("lbr")
    abs_dir, bp_dir = root / "abs", root / "bp"
    write_fake_abstraction(abs_dir)
    subprocess.run([str(BUILD / "pk_train"), "--name", "t", "--abstraction", str(abs_dir),
                    "--betting", "tiny", "--threads", "1", "--iterations", "5000",
                    "--out", str(bp_dir)], check=True, capture_output=True)
    return BlueprintBot(str(bp_dir), str(abs_dir), betting="tiny")


def test_parse_bets_and_rounds():
    assert lbr.parse_bets("fc") == ((), False)
    assert lbr.parse_bets("fcpa") == ((1.0,), True)
    assert lbr.parse_bets("0.5,1,a") == ((0.5, 1.0), True)
    assert lbr.parse_rounds("3-4") == 2
    assert lbr.parse_rounds("2-4") == 1
    with pytest.raises(ValueError):
        lbr.parse_rounds("1-4")


def test_nuts_on_river_shoves_into_a_calling_station():
    st = state("ck/kk/kk/")  # river, BB (seat 0) to act first
    hole, board = _pk.parse_cards("AsKs"), _pk.parse_cards("QsJsTs2c3d")
    opp = FixedOpponent(CheckCallBot())
    assert lbr.choose(st, hole, board, uniform(hole, board), opp, CFG) == f"b{st.legal()['max_to']}"


def test_bluffs_when_the_bot_always_folds():
    st = state("ck/kk/kk/")
    hole, board = _pk.parse_cards("3c4d"), _pk.parse_cards("AsKsQh8d6c")  # no showdown value
    token = lbr.choose(st, hole, board, uniform(hole, board), AlwaysFolds(), CFG)
    assert token.startswith("b")


def test_folds_trash_to_a_big_bet_from_a_strong_range():
    st = state("ck/kk/kk/b2000")  # river, BB bet 2000 into 200; SB (LBR) to act
    hole, board = _pk.parse_cards("3c4d"), _pk.parse_cards("AsKsQh8d6c")
    w = [0.0] * len(lbr.COMBOS)
    aces = [i for i, (a, b) in enumerate(lbr.COMBOS) if a // 4 == 12 and b // 4 == 12]
    for i in aces:
        w[i] = 1.0
    opp = FixedOpponent(CheckCallBot())
    assert lbr.choose(st, hole, board, w, opp, LbrConfig((), False)) == "f"


def test_lbr_crushes_a_calling_station():
    r = lbr.run(FixedOpponent(CheckCallBot()), CFG, deals=200, seed=3)
    assert r.bb_per_100 > 1000  # the paper: ~4900 bb/100 for fcpa 3-4 vs always-call


def test_lbr_beats_a_pot_bettor():
    r = lbr.run(FixedOpponent(PotBetBot()), CFG, deals=200, seed=4)
    assert r.bb_per_100 > 0


def test_lbr_vs_blueprint_is_legal_and_reproducible(blueprint):
    opp = PolicyOpponent(blueprint)
    a = lbr.run(opp, LbrConfig((0.5, 1.0), True, 1, "0.5,1,a"), deals=30, seed=5)  # rounds 2-4
    b = lbr.run(opp, LbrConfig((0.5, 1.0), True, 1, "0.5,1,a"), deals=30, seed=5)
    assert a == b  # st.apply raises on any illegal action, so finishing means all were legal


def test_range_tracking_keeps_the_bots_real_hand(blueprint):
    """play_hand raises if an opponent action empties the range (its real combo must survive)."""
    lbr.run(PolicyOpponent(blueprint), CFG, deals=40, seed=6)


@pytest.fixture(scope="module")
def search_bot(blueprint):
    from poker_agent.bots import SearchBot
    bot = SearchBot.__new__(SearchBot)  # reuse the fixture's loaded blueprint
    bot._seed, bot.blueprint = 0, blueprint.policy
    bot.policy = _pk.SearchPolicy(blueprint.policy, iterations=30)
    return bot


def test_lbr_vs_search_bot_tracks_ranges_through_river_solves(search_bot):
    """The river strategy LBR reads (range_probs) is the one the bot plays (act)."""
    r = lbr.run(PolicyOpponent(search_bot), CFG, deals=15, seed=7)
    assert r.deals == 15


def test_parallel_workers_match_serial(blueprint):
    opp = PolicyOpponent(blueprint)
    assert lbr.run(opp, CFG, deals=12, seed=8, workers=2) == lbr.run(opp, CFG, deals=12, seed=8)

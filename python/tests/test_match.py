import random

from poker_agent.bots import CheckCallBot, EquityBot
from poker_agent.match import blueprint_args, make_bot, play_deal, play_mirrored


class FoldBot:
    name = "fold"

    def act(self, obs):
        legal = obs.state.legal()
        return "f" if legal["fold"] else "k" if legal["check"] else "c"


def test_bot_against_itself_is_exactly_zero():
    r = play_mirrored(CheckCallBot(), CheckCallBot(), deals=500, seed=1)
    assert r.a_chips == 0
    assert r.bb_per_100 == 0


def test_equity_bot_beats_check_call():
    r = play_mirrored(EquityBot(iters=300), CheckCallBot(), deals=2000, seed=2)
    assert r.bb_per_100 > 0
    assert r.ci95 > 0


def test_fold_bot_loses_exactly_small_blind_as_sb():
    rng = random.Random(3)
    for _ in range(200):
        cards = rng.sample(range(52), 9)
        assert play_deal(FoldBot(), CheckCallBot(), a_seat=1, cards=cards) == -50


def test_match_is_deterministic():
    a = play_mirrored(EquityBot(iters=200), CheckCallBot(), deals=200, seed=7)
    b = play_mirrored(EquityBot(iters=200), CheckCallBot(), deals=200, seed=7)
    assert a == b


def test_rates_are_per_hand():
    r = play_mirrored(FoldBot(), CheckCallBot(), deals=100, seed=4)
    assert r.bb_per_100 == r.a_chips / 100 / (2 * r.deals) * 100


def test_make_bot_parses_names():
    assert make_bot("checkcall").name == "checkcall"


def test_blueprint_spec_uses_env_defaults(monkeypatch):
    monkeypatch.setenv("PK_ABSTRACTION_DIR", "/abs/env")
    monkeypatch.delenv("PK_BETTING", raising=False)
    assert blueprint_args("blueprint:/bp") == ("/bp", "/abs/env", "small")


def test_blueprint_spec_overrides_abstraction_and_betting(monkeypatch):
    monkeypatch.delenv("PK_ABSTRACTION_DIR", raising=False)
    assert blueprint_args("blueprint:/bp@/abs/m1000@medium") == ("/bp", "/abs/m1000", "medium")


def test_multithreaded_match_matches_single_thread():
    r1 = play_mirrored(EquityBot(iters=100), CheckCallBot(), deals=200, seed=9, threads=1)
    r4 = play_mirrored(EquityBot(iters=100), CheckCallBot(), deals=200, seed=9, threads=4)
    assert r1 == r4
    assert r4.bb_per_100 > 0

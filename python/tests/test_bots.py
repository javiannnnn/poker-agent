import random

import pytest

from poker_agent import _pk
from poker_agent.bots import BOTS, CheckCallBot, EquityBot, Observation, PotBetBot

HOLE = _pk.parse_cards("AsKd")
FULL_BOARD = _pk.parse_cards("2c7h9dJsQh")
BOARD_LEN = [0, 3, 4, 5]


def random_legal_token(legal: dict, rng: random.Random) -> str:
    options = []
    if legal["fold"]:
        options.append("f")
    if legal["check"]:
        options.append("k")
    if legal["call"]:
        options.append("c")
    if legal["bet"]:
        options.append(f"b{rng.randint(legal['min_to'], legal['max_to'])}")
    return rng.choice(options)


def random_states(n: int, seed: int = 0):
    rng = random.Random(seed)
    states = []
    while len(states) < n:
        st = _pk.HandState()
        for _ in range(rng.randint(0, 8)):
            if st.is_terminal():
                break
            st.apply(random_legal_token(st.legal(), rng))
        if not st.is_terminal():
            states.append(st)
    return states


def obs_for(st) -> Observation:
    return Observation(seat=st.to_act(), hole=HOLE, board=FULL_BOARD[: BOARD_LEN[st.street()]], state=st)


@pytest.mark.parametrize("name", sorted(BOTS))
def test_bot_always_returns_a_legal_token(name):
    bot = BOTS[name]()
    for st in random_states(500):
        token = bot.act(obs_for(st))
        _pk.parse_action_string(st.action_string()).apply(token)  # raises if illegal


def test_check_call_checks_when_possible_and_calls_otherwise():
    bot = CheckCallBot()
    assert bot.act(obs_for(_pk.parse_action_string("c"))) == "k"
    assert bot.act(obs_for(_pk.HandState())) == "c"


def test_pot_bet_opens_to_pot_size():
    # SB faces 50 to call into a 150 pot: pot-sized raise = 100 + 150 + 50 = 300.
    assert PotBetBot().act(obs_for(_pk.HandState())) == "b300"


def test_pot_bet_clamps_to_stack():
    # BB faces 16200: pot-sized raise would be 16200 + 21600 + 10800 = 48600 > stack.
    st = _pk.parse_action_string("b200b600b1800b5400b16200")
    assert PotBetBot().act(obs_for(st)) == "b20000"


def test_equity_bot_folds_trash_to_big_bet():
    st = _pk.parse_action_string("b20000")
    obs = Observation(seat=st.to_act(), hole=_pk.parse_cards("7c2d"), board=[], state=st)
    assert EquityBot().act(obs) == "f"


def test_equity_bot_raises_with_aces():
    obs = Observation(seat=1, hole=_pk.parse_cards("AsAh"), board=[], state=_pk.HandState())
    assert EquityBot().act(obs).startswith("b")

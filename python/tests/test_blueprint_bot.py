import os
import subprocess
from pathlib import Path

import pytest

from poker_agent import _pk
from poker_agent.bots import BlueprintBot, Observation

from helpers import random_states

BUILD = Path(os.environ.get("PK_BUILD_DIR", Path.home() / ".cache/poker_agent/build"))
SIZES = {"flop.u16": 1286792, "turn.u16": 13960050, "river.u16": 123156254}
BOARD = _pk.parse_cards("2c7h9dJsQh")
HOLE = _pk.parse_cards("AsKd")


def write_fake_abstraction(d: Path) -> None:
    """Two buckets per postflop street: bucket = index % 2 (little-endian uint16)."""
    d.mkdir(parents=True, exist_ok=True)
    for name, n in SIZES.items():
        (d / name).write_bytes(b"\x00\x00\x01\x00" * (n // 2) + b"\x00\x00" * (n % 2))
    (d / "meta.json").write_text('{"name": "fake", "k": [169, 2, 2, 2], "version": 1}\n')


@pytest.fixture(scope="module")
def blueprint(tmp_path_factory):
    root = tmp_path_factory.mktemp("bp")
    abs_dir, bp_dir = root / "abs", root / "bp"
    write_fake_abstraction(abs_dir)
    subprocess.run([str(BUILD / "pk_train"), "--name", "t", "--abstraction", str(abs_dir),
                    "--betting", "tiny", "--threads", "1", "--iterations", "5000",
                    "--out", str(bp_dir)], check=True, capture_output=True)
    return BlueprintBot(str(bp_dir), str(abs_dir), betting="tiny")


def test_blueprint_bot_returns_legal_tokens(blueprint):
    board_len = [0, 3, 4, 5]
    for st in random_states(500, seed=3):
        obs = Observation(seat=st.to_act(), hole=HOLE, board=BOARD[: board_len[st.street()]], state=st)
        token = blueprint.act(obs)
        _pk.parse_action_string(st.action_string()).apply(token)  # raises if illegal


def test_blueprint_action_probs_sum_to_one(blueprint):
    st = _pk.HandState()
    probs = blueprint.policy.action_probs(st, HOLE, [])
    assert abs(sum(probs.values()) - 1.0) < 1e-5


def test_unknown_betting_preset_raises(blueprint):
    with pytest.raises(ValueError):
        _pk.BlueprintPolicy("x", "y", "nope")


def test_blueprint_self_play_is_exactly_zero(blueprint):
    from poker_agent.match import play_mirrored
    r = play_mirrored(blueprint, blueprint, deals=200, seed=1)
    assert r.a_chips == 0


def test_blueprint_decisions_are_deterministic(blueprint):
    st = _pk.parse_action_string("b300")
    obs = Observation(seat=0, hole=HOLE, board=[], state=st)
    assert len({blueprint.act(obs) for _ in range(20)}) == 1

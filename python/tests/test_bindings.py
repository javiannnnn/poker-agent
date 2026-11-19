import pytest

from poker_agent import _pk


def test_parses_terminal_action_string():
    assert _pk.parse_action_string("b200c/kk/kk/kk").is_terminal()


def test_bad_action_string_raises_value_error():
    with pytest.raises(ValueError):
        _pk.parse_action_string("b150")


def test_illegal_apply_raises_value_error():
    with pytest.raises(ValueError, match="illegal bet size"):
        _pk.HandState().apply("b150")


def test_fresh_state_legal_actions():
    legal = _pk.HandState().legal()
    assert legal == {
        "fold": True, "check": False, "call": True, "call_amount": 50,
        "bet": True, "min_to": 200, "max_to": 20000,
    }


def test_apply_updates_state():
    st = _pk.HandState()
    st.apply("c")
    st.apply("k")
    assert st.street() == 1
    assert st.to_act() == 0
    assert st.action_string() == "ck/"


def test_equity_of_aces():
    assert abs(_pk.equity_vs_random(_pk.parse_cards("AsAh"), [], 50000, 1) - 0.852) < 0.01


def test_eval7_and_category():
    rank = _pk.eval7(_pk.parse_cards("AsKsQsJsTs2c3d"))
    assert _pk.category(rank) == 8


def test_card_str_round_trip():
    assert [_pk.card_str(c) for c in _pk.parse_cards("Td2c")] == ["Td", "2c"]


def test_net_chips_on_fold_without_cards():
    st = _pk.parse_action_string("f")
    assert st.net_chips(0, [], None, None) == 50


def test_net_chips_at_showdown():
    st = _pk.parse_action_string("b300c/kk/kk/kk")
    pc = _pk.parse_cards
    assert st.net_chips(1, pc("AsAh"), pc("KsKh"), pc("2c7d9hJsQd")) == 300

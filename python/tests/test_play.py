import json

from poker_agent.bots import CheckCallBot
from poker_agent.hand_log import HandLog
from poker_agent.play import play_hand, run_session
from poker_agent.slumbot_client import SlumbotError

BOARD5 = ["2c", "7h", "9d", "Js", "Qh"]


class FakeClient:
    """Scripted Slumbot: a list of hands, each a list of responses (Exception = raise)."""

    def __init__(self, hands):
        self.hands = [list(h) for h in hands]
        self.acts = []

    def _next(self):
        r = self.hands[0].pop(0)
        if not self.hands[0]:
            self.hands.pop(0)
        if isinstance(r, Exception):
            raise r
        return r

    def new_hand(self):
        return self._next()

    def act(self, incr):
        self.acts.append(incr)
        return self._next()


def normal_hand(winnings=100):
    return [
        {"token": "t", "action": "", "client_pos": 1, "hole_cards": ["As", "Kd"], "board": []},
        {"action": "ck/k", "board": BOARD5[:3]},
        {"action": "ck/kk/kk/kk", "board": BOARD5, "winnings": winnings, "bot_hole_cards": ["2d", "3d"]},
    ]


def test_normal_hand_record_matches_server_result():
    client = FakeClient([normal_hand(100)])
    rec = play_hand(client, CheckCallBot())
    assert client.acts == ["c", "k"]
    assert rec["winnings"] == 100
    assert rec["action"] == "ck/kk/kk/kk"
    assert rec["hole_cards"] == ["As", "Kd"]
    assert rec["board"] == BOARD5
    assert rec["bot_hole_cards"] == ["2d", "3d"]
    assert rec["client_pos"] == 1
    assert rec["error"] is None
    assert rec["raw"]["winnings"] == 100


def test_hand_over_in_new_hand_response_makes_no_act_call():
    client = FakeClient([[{"token": "t", "action": "f", "client_pos": 0,
                           "hole_cards": ["As", "Kd"], "board": [], "winnings": 50}]])
    rec = play_hand(client, CheckCallBot())
    assert client.acts == []
    assert rec["winnings"] == 50


def test_server_error_is_recorded_not_raised():
    hand = normal_hand()[:1] + [SlumbotError("Illegal action", {"error_msg": "Illegal action"})]
    rec = play_hand(FakeClient([hand]), CheckCallBot())
    assert "Illegal action" in rec["error"]
    assert rec["winnings"] is None


def test_seat_mismatch_is_recorded_as_error():
    # client_pos 0 = big blind, but at action "" the small blind is to act.
    hand = [{"token": "t", "action": "", "client_pos": 0, "hole_cards": ["As", "Kd"], "board": []}]
    rec = play_hand(FakeClient([hand]), CheckCallBot())
    assert "seat" in rec["error"]


def test_run_session_counts_errors_and_continues(tmp_path):
    bad = normal_hand()[:1] + [SlumbotError("Illegal action", {})]
    client = FakeClient([normal_hand(100), bad, normal_hand(-300)])
    log = HandLog(tmp_path / "run.jsonl")
    stats = run_session(client, CheckCallBot(), hands=3, log=log, out=lambda *_: None)
    assert stats.hands == 2
    assert stats.errors == 1
    assert stats.total_chips == -200
    assert stats.bb_per_100 == -200 / 100 / 2 * 100
    lines = (tmp_path / "run.jsonl").read_text().splitlines()
    assert [json.loads(l)["hand_index"] for l in lines] == [0, 1, 2]


def test_run_session_stops_after_consecutive_errors(tmp_path):
    bad = normal_hand()[:1] + [SlumbotError("down", {})]
    client = FakeClient([bad] * 10)
    stats = run_session(client, CheckCallBot(), hands=10, log=HandLog(tmp_path / "x.jsonl"),
                        out=lambda *_: None)
    assert stats.errors == 5
    assert stats.hands == 0


# --- final-review fixes ---


def test_null_winnings_mid_hand_keeps_playing():
    hand = normal_hand(100)
    hand[1]["winnings"] = None
    client = FakeClient([hand])
    rec = play_hand(client, CheckCallBot())
    assert client.acts == ["c", "k"]
    assert rec["winnings"] == 100


def test_non_integer_winnings_is_protocol_error(tmp_path):
    hand = normal_hand()
    hand[2]["winnings"] = "abc"
    stats = run_session(FakeClient([hand]), CheckCallBot(), hands=1,
                        log=HandLog(tmp_path / "x.jsonl"), out=lambda *_: None)
    assert stats.errors == 1


def test_terminal_action_without_winnings_is_protocol_error():
    hand = normal_hand()[:1] + [{"action": "f", "board": []}]
    client = FakeClient([hand])
    client.hands[0][0]["action"] = ""
    rec = play_hand(client, CheckCallBot())
    assert "ProtocolError" in rec["error"]
    assert client.acts == ["c"]


def test_http_error_is_recorded_not_raised():
    import requests
    hand = normal_hand()[:1] + [requests.HTTPError("boom")]
    rec = play_hand(FakeClient([hand]), CheckCallBot())
    assert "HTTPError" in rec["error"]


def test_token_is_not_logged():
    rec = play_hand(FakeClient([[{"token": "secret", "action": "f", "client_pos": 0,
                                   "hole_cards": ["As", "Kd"], "board": [], "winnings": 50}]]),
                    CheckCallBot())
    assert "token" not in rec["raw"]

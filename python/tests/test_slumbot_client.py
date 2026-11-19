import pytest

from poker_agent.slumbot_client import SlumbotClient, SlumbotError, TransientHTTPError


class FakeTime:
    def __init__(self):
        self.now = 100.0
        self.sleeps = []

    def clock(self):
        return self.now

    def sleep(self, s):
        self.sleeps.append(s)
        self.now += s


class FakePost:
    """Returns scripted responses in order; an Exception instance is raised instead."""

    def __init__(self, *responses):
        self.responses = list(responses)
        self.calls = []

    def __call__(self, path, body):
        self.calls.append((path, dict(body)))
        r = self.responses.pop(0)
        if isinstance(r, Exception):
            raise r
        return r


def make(post):
    t = FakeTime()
    return SlumbotClient(post=post, clock=t.clock, sleep=t.sleep), t


def test_token_from_new_hand_is_sent_on_act():
    post = FakePost({"token": "T1", "action": ""}, {"action": "k"})
    client, _ = make(post)
    client.new_hand()
    client.act("k")
    assert post.calls[0] == ("/api/new_hand", {})
    assert post.calls[1] == ("/api/act", {"token": "T1", "incr": "k"})


def test_changed_token_is_adopted():
    post = FakePost({"token": "T1"}, {"token": "T2"}, {})
    client, _ = make(post)
    client.new_hand()
    client.act("c")
    client.act("k")
    assert post.calls[2][1]["token"] == "T2"
    assert client.token == "T2"


def test_new_hand_resends_existing_token():
    post = FakePost({"token": "T1"}, {})
    client, _ = make(post)
    client.new_hand()
    client.new_hand()
    assert post.calls[1] == ("/api/new_hand", {"token": "T1"})


def test_back_to_back_requests_are_spaced_by_min_gap():
    post = FakePost({"token": "T"}, {})
    client, t = make(post)
    client.new_hand()
    client.act("k")
    assert sum(t.sleeps) >= 0.5


def test_transient_errors_back_off_then_succeed():
    post = FakePost(TransientHTTPError("429"), TransientHTTPError("503"), {"token": "T"})
    client, t = make(post)
    assert client.new_hand() == {"token": "T"}
    assert 1 in t.sleeps and 2 in t.sleeps


def test_gives_up_after_six_transient_failures():
    post = FakePost(*[TransientHTTPError("timeout")] * 6)
    client, _ = make(post)
    with pytest.raises(TransientHTTPError):
        client.new_hand()
    assert len(post.calls) == 6


def test_error_msg_raises_slumbot_error():
    post = FakePost({"error_msg": "Illegal action"})
    client, _ = make(post)
    with pytest.raises(SlumbotError, match="Illegal action") as exc:
        client.act("k")
    assert exc.value.response == {"error_msg": "Illegal action"}


def test_login_from_env_without_credentials_makes_no_request(monkeypatch):
    monkeypatch.delenv("SLUMBOT_USER", raising=False)
    monkeypatch.delenv("SLUMBOT_PASS", raising=False)
    post = FakePost()
    client, _ = make(post)
    assert client.login_from_env() is False
    assert post.calls == []


def test_login_from_env_adopts_token(monkeypatch):
    monkeypatch.setenv("SLUMBOT_USER", "u")
    monkeypatch.setenv("SLUMBOT_PASS", "p")
    post = FakePost({"token": "L"})
    client, _ = make(post)
    assert client.login_from_env() is True
    assert post.calls == [("/api/login", {"username": "u", "password": "p"})]
    assert client.token == "L"


# --- final-review fixes ---

from poker_agent.slumbot_client import RateLimitedError, requests_post


def test_expired_token_on_new_hand_retries_without_token():
    post = FakePost({"token": "T1"}, {"error_msg": "Invalid token"}, {"token": "T2"})
    client, _ = make(post)
    client.new_hand()
    assert client.new_hand() == {"token": "T2"}
    assert post.calls[1][1] == {"token": "T1"}
    assert post.calls[2] == ("/api/new_hand", {})


def test_act_is_not_retried_after_timeout():
    post = FakePost(TransientHTTPError("timeout"), {})
    client, _ = make(post)
    with pytest.raises(TransientHTTPError):
        client.act("c")
    assert len(post.calls) == 1


def test_act_is_retried_after_rate_limit():
    post = FakePost(RateLimitedError("429"), {"action": "c"})
    client, _ = make(post)
    assert client.act("c") == {"action": "c"}
    assert len(post.calls) == 2


class FakeResponse:
    def __init__(self, status, body=None):
        self.status_code = status
        self._body = body

    def json(self):
        if self._body is None:
            raise ValueError("not json")
        return self._body


class FakeSession:
    def __init__(self, response):
        self.response = response

    def post(self, url, json, timeout):
        return self.response


def test_non_json_4xx_becomes_slumbot_error():
    post = requests_post(session=FakeSession(FakeResponse(403)))
    with pytest.raises(SlumbotError, match="HTTP 403"):
        post("/api/new_hand", {})


def test_429_becomes_rate_limited_error():
    post = requests_post(session=FakeSession(FakeResponse(429)))
    with pytest.raises(RateLimitedError):
        post("/api/act", {})

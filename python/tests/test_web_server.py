from __future__ import annotations

import json
import threading
import urllib.request
from http.server import ThreadingHTTPServer

from poker_agent.bots import EquityBot
from poker_agent.web_server import aggregate_opp_range_13x13, decide_payload, make_handler


def test_aggregate_opp_range_13x13_shape_and_bounds():
    mat = aggregate_opp_range_13x13([1.0] * 1326)
    assert len(mat) == 13
    assert all(len(row) == 13 for row in mat)
    assert all(0.0 <= v <= 1.0 for row in mat for v in row)


def test_decide_payload_equity_fallback_contract():
    bot = EquityBot()
    out = decide_payload(
        bot,
        {
            "handNumber": 3,
            "actionString": "b250c/",
            "botCards": ["Qs", "Js"],
            "heroCards": ["Ad", "Kc"],
            "board": ["Ks", "9d", "6s"],
            "botStack": 19750,
            "heroStack": 19750,
            "dealer": "hero",
        },
    )
    assert out["action"] in ("fold", "check", "call", "bet", "raise", "all-in")
    an = out["analysis"]
    assert an["source"] == "local-api"
    assert len(an["botStrategyMatrix"]) == 13
    assert len(an["oppRangeMatrix"]) == 13
    assert an["policyConviction"] == 100


def test_http_health_and_decide():
    bot = EquityBot()
    server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(bot))
    port = server.server_address[1]
    t = threading.Thread(target=server.serve_forever, daemon=True)
    t.start()
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/health") as resp:
            health = json.loads(resp.read().decode("utf-8"))
        assert health == {"ok": True, "bot": "equity"}

        req = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/decide",
            data=json.dumps(
                {
                    "handNumber": 1,
                    "actionString": "",
                    "botCards": ["As", "Kd"],
                    "board": [],
                }
            ).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req) as resp:
            body = json.loads(resp.read().decode("utf-8"))
        assert "analysis" in body
        assert body["analysis"]["street"] == "preflop"
    finally:
        server.shutdown()
        server.server_close()

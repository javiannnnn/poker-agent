"""Local HTTP JSON server exposing C++ poker engine introspection for the Next.js UI."""

from __future__ import annotations

import argparse
import json
import math
import os
import random
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any

from poker_agent import _pk
from poker_agent.bots import BlueprintBot, EquityBot, Observation, SearchBot

RANKS = ["A", "K", "Q", "J", "T", "9", "8", "7", "6", "5", "4", "3", "2"]
RANK_INDEX = {r: i for i, r in enumerate(RANKS)}


def _card_obj(card_str: str) -> dict[str, str]:
    return {"rank": card_str[0], "suit": card_str[1]}


def _hand_class_coords(c0: int, c1: int) -> tuple[int, int]:
    s0 = _pk.card_str(c0)
    s1 = _pk.card_str(c1)
    i0 = RANK_INDEX[s0[0]]
    i1 = RANK_INDEX[s1[0]]
    if i0 == i1:
        return i0, i1
    hi, lo = min(i0, i1), max(i0, i1)
    return (hi, lo) if s0[1] == s1[1] else (lo, hi)


def aggregate_opp_range_13x13(opp_weights: list[float]) -> list[list[float]]:
    """Aggregate 1,326 combo weights into a normalized 13x13 reach matrix (0..1)."""
    combos = _pk.combos()
    sums = [[0.0] * 13 for _ in range(13)]
    counts = [[0] * 13 for _ in range(13)]
    for idx, (c0, c1) in enumerate(combos):
        r, c = _hand_class_coords(c0, c1)
        w = opp_weights[idx] if idx < len(opp_weights) else 0.0
        sums[r][c] += w
        counts[r][c] += 1
    means = [
        [sums[r][c] / counts[r][c] if counts[r][c] else 0.0 for c in range(13)]
        for r in range(13)
    ]
    max_v = max((v for row in means for v in row), default=1.0)
    if max_v <= 0.0:
        return [[0.0] * 13 for _ in range(13)]
    return [[round(means[r][c] / max_v, 3) for c in range(13)] for r in range(13)]


def aggregate_strategy_13x13(
    slot_combo_probs: list[tuple[int, list[float]]],
) -> list[list[list[float]]]:
    """Aggregate per-action 1,326 combo probabilities into 13x13x5 [fold, passive, betS, betB, allin]."""
    combos = _pk.combos()
    acc = [[[0.0] * 5 for _ in range(13)] for _ in range(13)]
    counts = [[0] * 13 for _ in range(13)]
    for idx, (c0, c1) in enumerate(combos):
        r, c = _hand_class_coords(c0, c1)
        counts[r][c] += 1
        for slot, probs in slot_combo_probs:
            if idx < len(probs):
                acc[r][c][slot] += probs[idx]
    out: list[list[list[float]]] = []
    for r in range(13):
        row: list[list[float]] = []
        for c in range(13):
            n = counts[r][c] or 1
            vec = [acc[r][c][s] / n for s in range(5)]
            tot = sum(vec)
            row.append([round(v / tot, 4) for v in vec] if tot > 0 else [0.0, 1.0, 0.0, 0.0, 0.0])
        out.append(row)
    return out


def _action_type_from_token(token: str, to_call: int, max_to: int) -> tuple[str, int]:
    if token == "f":
        return "fold", 0
    if token == "k":
        return "check", 0
    if token == "c":
        return "call", to_call
    if token.startswith("b"):
        amt = int(token[1:])
        if amt >= max_to:
            return "all-in", amt
        return ("bet" if to_call == 0 else "raise"), amt
    return "check", 0


def _slot_for_action(action_type: str, amount: int, pot: int) -> int:
    if action_type == "fold":
        return 0
    if action_type in ("check", "call"):
        return 1
    if action_type == "all-in":
        return 4
    return 2 if pot > 0 and amount <= pot * 1.25 else 3


def load_bot_from_env() -> BlueprintBot | SearchBot | EquityBot:
    bp = os.environ.get("PK_BLUEPRINT_DIR")
    ab = os.environ.get("PK_ABSTRACTION_DIR")
    betting = os.environ.get("PK_BETTING", "small")
    iters = int(os.environ.get("PK_SEARCH_ITERS", "200"))
    turn_iters = int(os.environ.get("PK_TURN_ITERS", "200"))
    flop_iters = int(os.environ.get("PK_FLOP_ITERS", "60"))
    multi_cont = os.environ.get("PK_MULTI_CONT", "1").lower() in ("1", "true", "yes")
    safe_res = os.environ.get("PK_SAFE_RESOLVING", "1").lower() in ("1", "true", "yes")
    purify = os.environ.get("PK_PURIFY_THRESHOLD")
    if bp and ab:
        return SearchBot(
            bp, ab, betting=betting, iterations=iters,
            turn_iterations=turn_iters, multi_continuation=multi_cont,
            safe_resolving=safe_res,
            purify_threshold=float(purify) if purify is not None else None,
            flop_iterations=flop_iters,
        )
    return EquityBot()


def decide_payload(bot: Any, req: dict[str, Any]) -> dict[str, Any]:
    action_str = req.get("actionString", "")
    state = _pk.parse_action_string(action_str) if action_str else _pk.HandState()
    bot_cards_str: list[str] = req["botCards"]
    board_str: list[str] = req.get("board", [])
    hole = _pk.parse_cards("".join(bot_cards_str))
    board = _pk.parse_cards("".join(board_str)) if board_str else []

    street_idx = state.street()
    street_names = ["preflop", "flop", "turn", "river"]
    street = street_names[street_idx]
    legal = state.legal()
    to_call = legal["call_amount"]
    pot = state.pot()
    pot_odds = to_call / (pot + to_call) if to_call > 0 else 0.0
    bot_seat = state.to_act()
    opp_seat = 1 - bot_seat
    bot_stack = req.get("botStack", 20000 - state.committed(bot_seat))
    hero_stack = req.get("heroStack", 20000 - state.committed(opp_seat))
    spr = round(bot_stack / pot, 2) if pot > 0 else 10.0

    # Fallback EquityBot path when no trained blueprint is loaded
    if isinstance(bot, EquityBot):
        obs = Observation(seat=bot_seat, hole=hole, board=board, state=state)
        chosen_tok = bot.act(obs)
        act_type, act_amt = _action_type_from_token(chosen_tok, to_call, legal["max_to"])
        eq = round(_pk.equity_vs_random(hole, board, 1000, 1) * 100.0, 1)
        probs = [
            {
                "id": chosen_tok,
                "token": chosen_tok,
                "label": chosen_tok.upper(),
                "action": act_type,
                "amount": act_amt if act_amt > 0 else None,
                "probability": 1.0,
                "rawProbability": 1.0,
                "purified": False,
                "evBb": 0.0,
                "regretBb": 0.0,
                "winPct": eq,
                "foldEqPct": 0.0,
                "showdownEqPct": eq,
            }
        ]
        mat = [[[0.0, 1.0, 0.0, 0.0, 0.0] for _ in range(13)] for _ in range(13)]
        opp_mat = [[0.5 for _ in range(13)] for _ in range(13)]
        return {
            "action": act_type,
            "amount": act_amt if act_amt > 0 else None,
            "analysis": {
                "id": f"{req.get('handNumber', 1)}-{len(action_str)}",
                "handNumber": req.get("handNumber", 1),
                "street": street,
                "timestamp": 0,
                "pot": pot,
                "toCall": to_call,
                "spr": spr,
                "potOdds": round(pot_odds, 3),
                "botStack": bot_stack,
                "heroStack": hero_stack,
                "botBet": req.get("botBet", 0),
                "heroBet": req.get("heroBet", 0),
                "dealer": req.get("dealer", "hero"),
                "board": [_card_obj(c) for c in board_str],
                "botCards": [_card_obj(c) for c in bot_cards_str],
                "heroCards": [_card_obj(c) for c in req.get("heroCards", [])],
                "solverMode": "blueprint",
                "modeLabel": "EquityBot Fallback (No Blueprint Loaded)",
                "modeDetail": "Set PK_BLUEPRINT_DIR & PK_ABSTRACTION_DIR",
                "nodeId": 0,
                "bucketId": 0,
                "bucketTotal": 169,
                "handClass": "".join(bot_cards_str),
                "handCategory": street.title(),
                "boardTexture": "Live table",
                "equityVsRange": eq,
                "equityVsRandom": eq,
                "effectiveCombos": 1225,
                "totalUnblocked": 1225,
                "rangePct": 100.0,
                "offTreeTranslation": {"triggered": False, "note": "EquityBot baseline"},
                "runoutHistogram": None,
                "ochsProfile": None,
                "peerHands": [],
                "botStrategyMatrix": mat,
                "oppRangeMatrix": opp_mat,
                "policyConviction": 100,
                "policyEntropy": 0.0,
                "spotType": "Pure Decision",
                "evGapBb": 0.0,
                "rngRoll": 0.5,
                "winPct": eq,
                "purifyThreshold": 0.01,
                "actionHistory": [],
                "chosenActionId": chosen_tok,
                "chosenAction": act_type,
                "chosenAmount": act_amt,
                "probabilities": probs,
                "handTimeline": [],
                "summary": f"EquityBot fallback chose {chosen_tok} with {eq}% equity.",
                "source": "local-api",
            },
        }

    # Trained C++ BlueprintBot / SearchBot path
    bp: _pk.BlueprintPolicy = getattr(bot, "blueprint", bot.policy)
    is_river_search = isinstance(bot, SearchBot) and street_idx == 3

    if isinstance(bot, SearchBot):
        r0, r1 = bot.policy.bayesian_ranges(state, board)
        opp_range = r1 if opp_seat == 1 else r0
    else:
        opp_range = [1.0] * 1326

    unblocked = sum(1 for c0, c1 in _pk.combos() if c0 not in hole and c1 not in hole and c0 not in board and c1 not in board)
    eff_combos = sum(1 for w in opp_range if w > 1e-4)
    eq_range = round(_pk.equity_vs_range(hole, board, opp_range) * 100.0, 1) if board else round(_pk.equity_vs_random(hole, board, 2000, 1) * 100.0, 1)
    eq_random = round(_pk.equity_vs_random(hole, board, 2000, 1) * 100.0, 1)

    bp_info = bp.inspect(state, hole, board)
    probs_out: list[dict[str, Any]] = []
    slot_combo_probs: list[tuple[int, list[float]]] = []
    river_subgame = None

    if is_river_search:
        riv = bot.policy.inspect_river(state, hole, board)
        bp_map = riv["blueprint_probs"]
        for row in riv["actions"]:
            tok = row["token"]
            act_type, act_amt = _action_type_from_token(tok, to_call, legal["max_to"])
            probs_out.append(
                {
                    "id": tok,
                    "token": tok,
                    "label": tok.upper() if tok in ("f", "k", "c") else f"Bet {act_amt}",
                    "action": act_type,
                    "amount": act_amt if act_amt > 0 else None,
                    "probability": row["prob"],
                    "rawProbability": row["prob"],
                    "purified": row["prob"] < 0.01,
                    "evBb": round(row["ev_bb"], 2),
                    "regretBb": 0.0,
                    "winPct": round(row["win_pct"], 1),
                    "foldEqPct": round(row["fold_eq_pct"], 1),
                    "showdownEqPct": round(row["showdown_eq_pct"], 1),
                    "blueprintProb": round(bp_map.get(tok, 0.0), 3),
                }
            )
            slot = _slot_for_action(act_type, act_amt, pot)
            slot_combo_probs.append((slot, bot.policy.range_probs(state, board, tok)))
        river_subgame = {
            "iterations": riv["iterations"],
            "activeCombos": riv["active_combos"],
            "numNodes": riv["num_nodes"],
            "solveMs": round(riv["solve_ms"], 1),
            "exploitabilityPotPct": round(riv["exploitability_pot_pct"], 2),
            "exploitabilityBb": round(riv["exploitability_chips"] / 100.0, 2),
            "branches": [
                {
                    "id": b["branch"],
                    "label": b["branch"],
                    "evBb": 0.0,
                    "responses": [
                        {"label": r["token"], "pct": round(r["freq"] * 100), "note": "Solver response"}
                        for r in b["responses"][:3]
                    ],
                }
                for b in riv["child_summaries"][:3]
            ],
        }
    else:
        ev_rows = bp.rollout_action_evs(state, hole, board, opp_range, num_rollouts=400, seed=1)
        ev_by_tok = {r["token"]: r for r in ev_rows}
        raw_map = bp_info["raw_probs"]
        for tok, prob in bp_info["probs"].items():
            act_type, act_amt = _action_type_from_token(tok, to_call, legal["max_to"])
            evr = ev_by_tok.get(tok, {})
            probs_out.append(
                {
                    "id": tok,
                    "token": tok,
                    "label": tok.upper() if tok in ("f", "k", "c") else f"Bet {act_amt}",
                    "action": act_type,
                    "amount": act_amt if act_amt > 0 else None,
                    "probability": prob,
                    "rawProbability": raw_map.get(tok, prob),
                    "purified": raw_map.get(tok, prob) < 0.01,
                    "evBb": round(evr.get("ev_bb", 0.0), 2),
                    "regretBb": 0.0,
                    "winPct": round(evr.get("win_pct", eq_range), 1),
                    "foldEqPct": round(evr.get("fold_eq_pct", 0.0), 1),
                    "showdownEqPct": round(evr.get("showdown_eq_pct", eq_range), 1),
                }
            )
            slot = _slot_for_action(act_type, act_amt, pot)
            slot_combo_probs.append((slot, bp.range_probs(state, board, tok)))

    max_ev = max((p["evBb"] for p in probs_out), default=0.0)
    for p in probs_out:
        p["regretBb"] = round(p["evBb"] - max_ev, 2)

    entropy = -sum(p["probability"] * math.log2(p["probability"]) for p in probs_out if p["probability"] > 1e-6)
    max_ent = math.log2(max(2, len(probs_out)))
    conviction = round(max(0.0, min(100.0, (1.0 - entropy / max_ent) * 100.0)))

    rng_roll = round(random.random(), 3)
    rem = rng_roll
    chosen = next((p for p in probs_out if p["probability"] > 0), probs_out[0])
    for p in probs_out:
        if p["probability"] <= 0:
            continue
        rem -= p["probability"]
        if rem <= 0:
            chosen = p
            break

    hist = _pk.flop_histogram(hole, board) if street_idx == 1 else (_pk.turn_histogram(hole, board) if street_idx == 2 else None)
    ochs = _pk.river_ochs(hole, board) if street_idx == 3 else None

    return {
        "action": chosen["action"],
        "amount": chosen["amount"],
        "analysis": {
            "id": f"{req.get('handNumber', 1)}-{len(action_str)}",
            "handNumber": req.get("handNumber", 1),
            "street": street,
            "timestamp": 0,
            "pot": pot,
            "toCall": to_call,
            "spr": spr,
            "potOdds": round(pot_odds, 3),
            "botStack": bot_stack,
            "heroStack": hero_stack,
            "botBet": req.get("botBet", 0),
            "heroBet": req.get("heroBet", 0),
            "dealer": req.get("dealer", "hero"),
            "board": [_card_obj(c) for c in board_str],
            "botCards": [_card_obj(c) for c in bot_cards_str],
            "heroCards": [_card_obj(c) for c in req.get("heroCards", [])],
            "solverMode": "river-subgame" if is_river_search else "blueprint",
            "modeLabel": "SearchPolicy Exact Subgame Re-Solve" if is_river_search else "BlueprintPolicy + C++ Rollouts",
            "modeDetail": f"{river_subgame['iterations']} DCFR iters" if river_subgame else f"Node #{bp_info['node_id']} · Bucket #{bp_info['bucket_id']}",
            "nodeId": bp_info["node_id"],
            "bucketId": None if is_river_search else bp_info["bucket_id"],
            "bucketTotal": None if is_river_search else bp_info["num_buckets"],
            "handClass": "".join(bot_cards_str),
            "handCategory": street.title(),
            "boardTexture": "Live C++ Engine",
            "equityVsRange": eq_range,
            "equityVsRandom": eq_random,
            "effectiveCombos": eff_combos,
            "totalUnblocked": unblocked,
            "rangePct": round((eff_combos / max(1, unblocked)) * 100.0, 1),
            "offTreeTranslation": {
                "triggered": bp_info["translation"]["triggered"],
                "realToken": bp_info["translation"]["real_token"],
                "realFrac": f"{bp_info['translation']['real_frac']:.2f}x pot",
                "lowLabel": f"b{bp_info['translation']['low_to']}",
                "lowPct": round(bp_info["translation"]["low_prob"] * 100.0, 1),
                "highLabel": f"b{bp_info['translation']['high_to']}",
                "highPct": round(bp_info["translation"]["high_prob"] * 100.0, 1),
            },
            "runoutHistogram": hist,
            "ochsProfile": ochs,
            "peerHands": [],
            "botStrategyMatrix": aggregate_strategy_13x13(slot_combo_probs),
            "oppRangeMatrix": aggregate_opp_range_13x13(opp_range),
            "policyConviction": conviction,
            "policyEntropy": round(entropy, 3),
            "spotType": "Pure Decision" if chosen["probability"] >= 0.85 else "Equilibrium Mix",
            "evGapBb": 0.0,
            "rngRoll": rng_roll,
            "winPct": chosen["winPct"],
            "purifyThreshold": 0.01,
            "actionHistory": [],
            "chosenActionId": chosen["id"],
            "chosenAction": chosen["action"],
            "chosenAmount": chosen["amount"] or 0,
            "probabilities": probs_out,
            "riverSubgame": river_subgame,
            "handTimeline": [],
            "summary": f"Live C++ engine sampled {chosen['label']} ({round(chosen['probability']*100)}%, {chosen['evBb']:+.2f} BB).",
            "source": "local-api",
        },
    }


def make_handler(bot: Any):
    class Handler(BaseHTTPRequestHandler):
        def _send_json(self, status: int, payload: dict[str, Any]) -> None:
            body = json.dumps(payload).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
            self.send_header("Access-Control-Allow-Headers", "Content-Type")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_OPTIONS(self) -> None:
            self._send_json(200, {"ok": True})

        def do_GET(self) -> None:
            if self.path == "/api/health":
                self._send_json(200, {"ok": True, "bot": bot.name})
                return
            self._send_json(404, {"error": "not found"})

        def do_POST(self) -> None:
            if self.path != "/api/decide":
                self._send_json(404, {"error": "not found"})
                return
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length)
            try:
                req = json.loads(raw.decode("utf-8"))
                self._send_json(200, decide_payload(bot, req))
            except Exception as exc:
                self._send_json(400, {"error": str(exc)})

        def log_message(self, format: str, *args: Any) -> None:
            return

    return Handler


def main() -> None:
    parser = argparse.ArgumentParser(description="Run local poker_agent web API server")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    bot = load_bot_from_env()
    server = ThreadingHTTPServer((args.host, args.port), make_handler(bot))
    print(f"Serving {bot.name} on http://{args.host}:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()

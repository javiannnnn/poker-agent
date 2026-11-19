"""Play sessions against Slumbot.

Usage: python -m poker_agent.play --bot checkcall --hands 100 --log logs/run.jsonl
"""

from __future__ import annotations

import argparse
import time
from dataclasses import dataclass
from typing import Callable

import requests

from poker_agent import _pk
from poker_agent.bots import BOTS, Bot, Observation, seat_from_client_pos
from poker_agent.hand_log import HandLog
from poker_agent.slumbot_client import SlumbotClient, SlumbotError, TransientHTTPError

BIG_BLIND = 100
MAX_CONSECUTIVE_ERRORS = 5


class ProtocolError(Exception):
    """Server state disagrees with our engine."""


@dataclass
class SessionStats:
    hands: int = 0
    total_chips: int = 0
    errors: int = 0

    @property
    def bb_per_100(self) -> float:
        return self.total_chips / BIG_BLIND / self.hands * 100 if self.hands else 0.0


def _cards(strs: list[str] | None) -> list[int]:
    return _pk.parse_cards("".join(strs or []))


def play_hand(client, bot: Bot) -> dict:
    record = {"ts": time.time(), "bot": bot.name, "client_pos": None, "hole_cards": None,
              "board": [], "bot_hole_cards": None, "action": None, "winnings": None,
              "raw": None, "error": None}
    r: dict = {}
    try:
        r = client.new_hand()
        record["client_pos"] = r["client_pos"]
        record["hole_cards"] = r["hole_cards"]
        seat = seat_from_client_pos(r["client_pos"])
        hole = _cards(r["hole_cards"])
        while r.get("winnings") is None:
            state = _pk.parse_action_string(r["action"])
            if state.is_terminal():
                raise ProtocolError(f"hand over at {r['action']!r} but no winnings reported")
            if state.to_act() != seat:
                raise ProtocolError(f"seat mismatch: engine says seat {state.to_act()} to act "
                                    f"at {r['action']!r}, we are seat {seat}")
            obs = Observation(seat=seat, hole=hole, board=_cards(r.get("board")), state=state)
            r = client.act(bot.act(obs))
        if not isinstance(r["winnings"], int) or isinstance(r["winnings"], bool):
            raise ProtocolError(f"non-integer winnings {r['winnings']!r}")
        record["winnings"] = r["winnings"]
    except (SlumbotError, TransientHTTPError, ProtocolError, ValueError, KeyError,
            requests.RequestException) as e:
        record["error"] = f"{type(e).__name__}: {e}"
        r = getattr(e, "response", None) if isinstance(getattr(e, "response", None), dict) else r
    record["action"] = r.get("action")
    record["board"] = r.get("board") or []
    record["bot_hole_cards"] = r.get("bot_hole_cards")
    record["raw"] = {k: v for k, v in r.items() if k != "token"}  # token is a credential
    return record


def run_session(client, bot: Bot, hands: int, log: HandLog, progress_every: int = 100,
                out: Callable[..., None] = print) -> SessionStats:
    stats = SessionStats()
    consecutive_errors = 0
    for i in range(hands):
        record = play_hand(client, bot)
        record["hand_index"] = i
        log.write(record)
        if record["error"]:
            stats.errors += 1
            consecutive_errors += 1
            out(f"hand {i}: {record['error']}")
            if consecutive_errors >= MAX_CONSECUTIVE_ERRORS:
                out(f"stopping: {consecutive_errors} consecutive errors")
                break
            continue
        consecutive_errors = 0
        stats.hands += 1
        stats.total_chips += record["winnings"]
        if stats.hands % progress_every == 0:
            out(f"{stats.hands} hands: {stats.bb_per_100:+.1f} bb/100 ({stats.errors} errors)")
    return stats


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bot", choices=sorted(BOTS), default="checkcall")
    p.add_argument("--hands", type=int, default=100)
    p.add_argument("--log", default="logs/run.jsonl")
    args = p.parse_args()

    client = SlumbotClient()
    if client.login_from_env():
        print("logged in")
    stats = run_session(client, BOTS[args.bot](), args.hands, HandLog(args.log))
    print(f"done: {stats.hands} hands, {stats.total_chips:+d} chips, "
          f"{stats.bb_per_100:+.1f} bb/100, {stats.errors} errors")


if __name__ == "__main__":
    main()

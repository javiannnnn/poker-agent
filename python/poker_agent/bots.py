"""Bot protocol and simple baseline bots."""

from __future__ import annotations

import os
import zlib
from dataclasses import dataclass
from typing import Callable, Protocol

from poker_agent import _pk


@dataclass(frozen=True)
class Observation:
    seat: int  # 0 = big blind, 1 = small blind (engine Seat)
    hole: list[int]
    board: list[int]
    state: _pk.HandState


class Bot(Protocol):
    name: str

    def act(self, obs: Observation) -> str:
        """Return a Slumbot incr token: "k", "c", "f" or "b<to>"."""
        ...


def seat_from_client_pos(client_pos: int) -> int:
    """Slumbot client_pos -> engine seat. Believed 0 = big blind (verified in Task 8)."""
    if client_pos not in (0, 1):
        raise ValueError(f"unexpected client_pos {client_pos}")
    return client_pos


def passive(legal: dict) -> str:
    return "k" if legal["check"] else "c"


def pot_raise_to(state: _pk.HandState) -> int:
    legal = state.legal()
    street_max = state.street_committed(state.to_act()) + legal["call_amount"]
    to = street_max + state.pot() + legal["call_amount"]
    return max(legal["min_to"], min(to, legal["max_to"]))


class CheckCallBot:
    name = "checkcall"

    def act(self, obs: Observation) -> str:
        return passive(obs.state.legal())


class PotBetBot:
    name = "potbet"

    def act(self, obs: Observation) -> str:
        legal = obs.state.legal()
        return f"b{pot_raise_to(obs.state)}" if legal["bet"] else passive(legal)


class EquityBot:
    """Raise pot with equity >= threshold, call when equity beats pot odds, else check/fold."""

    name = "equity"

    def __init__(self, threshold: float = 0.6, iters: int = 2000, seed: int = 0):
        self.threshold = threshold
        self.iters = iters
        self._seed = seed

    def act(self, obs: Observation) -> str:
        self._seed += 1
        legal = obs.state.legal()
        equity = _pk.equity_vs_random(obs.hole, obs.board, self.iters, self._seed)
        if equity >= self.threshold and legal["bet"]:
            return f"b{pot_raise_to(obs.state)}"
        if legal["check"]:
            return "k"
        call = legal["call_amount"]
        return "c" if equity >= call / (obs.state.pot() + call) else "f"


class BlueprintBot:
    """Plays a trained CFR blueprint (C++ BlueprintPolicy) in the real game."""

    name = "blueprint"

    def __init__(self, blueprint_dir: str, abstraction_dir: str, betting: str = "small",
                 seed: int = 0):
        self.policy = _pk.BlueprintPolicy(blueprint_dir, abstraction_dir, betting)
        self._seed = seed

    def act(self, obs: Observation) -> str:
        # Seed from the situation itself: identical situations get identical decisions,
        # so mirrored deals cancel exactly and runs are reproducible.
        key = f"{self._seed}|{obs.hole}|{obs.board}|{obs.state.action_string()}"
        return self.policy.act(obs.state, obs.hole, obs.board, zlib.crc32(key.encode()))


class SearchBot(BlueprintBot):
    """The blueprint before the river; real-time re-solving on the river (C++ SearchPolicy)."""

    name = "search"

    def __init__(self, blueprint_dir: str, abstraction_dir: str, betting: str = "small",
                 seed: int = 0, iterations: int = 200, turn_iterations: int = -1,
                 multi_continuation: bool = True, safe_resolving: bool = True,
                 purify_threshold: float | None = None, flop_iterations: int = -1):
        super().__init__(blueprint_dir, abstraction_dir, betting, seed)
        self.iterations = iterations
        self.blueprint = self.policy
        if purify_threshold is not None:
            self.blueprint.set_purify_threshold(purify_threshold)
        self.policy = _pk.SearchPolicy(
            self.blueprint, iterations=iterations, turn_iterations=turn_iterations,
            multi_continuation=multi_continuation, safe_resolving=safe_resolving,
            flop_iterations=flop_iterations,
        )


def _blueprint_env() -> tuple[str, str, str]:
    try:
        bp, ab = os.environ["PK_BLUEPRINT_DIR"], os.environ["PK_ABSTRACTION_DIR"]
    except KeyError as e:
        raise RuntimeError(f"blueprint bot needs env var {e.args[0]}") from None
    return bp, ab, os.environ.get("PK_BETTING", "small")


def blueprint_from_env() -> BlueprintBot:
    """BlueprintBot configured by PK_BLUEPRINT_DIR, PK_ABSTRACTION_DIR, PK_BETTING."""
    return BlueprintBot(*_blueprint_env())


def search_from_env() -> SearchBot:
    """SearchBot on the same variables, plus PK_SEARCH_ITERS (river CFR iterations)."""
    return SearchBot(*_blueprint_env(), iterations=int(os.environ.get("PK_SEARCH_ITERS", "200")))


BOTS: dict[str, Callable[[], Bot]] = {
    CheckCallBot.name: CheckCallBot,
    PotBetBot.name: PotBetBot,
    EquityBot.name: EquityBot,
    BlueprintBot.name: blueprint_from_env,
    SearchBot.name: search_from_env,
}

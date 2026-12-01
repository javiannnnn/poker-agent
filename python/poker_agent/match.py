"""Local mirrored-deal matches between two bots, scored by the engine.

Each deal is played twice with seats swapped, cancelling most card luck.

Usage: python -m poker_agent.match --a blueprint --b equity --deals 10000 --seed 1
       (bot spec "blueprint:<dir>" loads that blueprint with PK_ABSTRACTION_DIR / PK_BETTING;
        "blueprint:<dir>@<abstraction_dir>@<betting>" sets them per bot)
"""

from __future__ import annotations

import argparse
import os
import random
import statistics
from dataclasses import dataclass

from poker_agent import _pk
from poker_agent.bots import BOTS, BlueprintBot, Bot, CheckCallBot, EquityBot, Observation, PotBetBot, SearchBot
from poker_agent.notify import Telegram

BIG_BLIND = 100
BOARD_LEN = [0, 3, 4, 5]


@dataclass(frozen=True)
class MatchResult:
    deals: int
    a_chips: int
    bb_per_100: float  # per hand; a mirrored deal is two hands
    ci95: float


def play_deal(a: Bot, b: Bot, a_seat: int, cards: list[int]) -> int:
    """Play one hand with A in `a_seat` (0 = BB, 1 = SB); returns A's net chips."""
    holes = [cards[0:2], cards[2:4]]
    board = cards[4:9]
    bots = {a_seat: a, 1 - a_seat: b}
    st = _pk.HandState()
    while not st.is_terminal():
        seat = st.to_act()
        obs = Observation(seat=seat, hole=holes[seat], board=board[: BOARD_LEN[st.street()]], state=st)
        st.apply(bots[seat].act(obs))
    return st.net_chips(a_seat, holes[a_seat], holes[1 - a_seat], board)


def _to_cpp_spec(bot: Bot) -> _pk.MatchBotSpec | None:
    if isinstance(bot, SearchBot):
        return _pk.MatchBotSpec.search(bot.blueprint, bot.iterations, bot._seed)
    if isinstance(bot, BlueprintBot):
        return _pk.MatchBotSpec.blueprint(bot.policy, bot._seed)
    if isinstance(bot, CheckCallBot):
        return _pk.MatchBotSpec.checkcall()
    if isinstance(bot, PotBetBot):
        return _pk.MatchBotSpec.potbet()
    if isinstance(bot, EquityBot):
        return _pk.MatchBotSpec.equity(bot.threshold, bot.iters, bot._seed)
    return None


def play_mirrored(a: Bot, b: Bot, deals: int, seed: int, threads: int = 0) -> MatchResult:
    sa, sb = _to_cpp_spec(a), _to_cpp_spec(b)
    if sa is not None and sb is not None:
        n_threads = threads if threads > 0 else (os.cpu_count() or 1)
        r = _pk.play_mirrored(sa, sb, deals, seed, n_threads)
        return MatchResult(deals=r["deals"], a_chips=r["a_chips"],
                           bb_per_100=r["bb_per_100"], ci95=r["ci95"])
    rng = random.Random(seed)
    pair_bb = []
    for _ in range(deals):
        cards = rng.sample(range(52), 9)
        pair_bb.append(sum(play_deal(a, b, seat, cards) for seat in (0, 1)) / BIG_BLIND)
    total_chips = round(sum(pair_bb) * BIG_BLIND)
    per_hand = 100 / 2
    ci = 1.96 * statistics.stdev(pair_bb) / deals**0.5 * per_hand if deals > 1 else float("inf")
    return MatchResult(deals=deals, a_chips=total_chips,
                       bb_per_100=total_chips / BIG_BLIND / (2 * deals) * 100, ci95=ci)


def blueprint_args(spec: str) -> tuple[str, str, str]:
    """(blueprint_dir, abstraction_dir, betting) from "blueprint:<dir>[@<abs>@<betting>]"."""
    parts = spec.split(":", 1)[1].split("@")
    if len(parts) == 3:
        return parts[0], parts[1], parts[2]
    return parts[0], os.environ["PK_ABSTRACTION_DIR"], os.environ.get("PK_BETTING", "small")


def make_bot(spec: str) -> Bot:
    if spec.startswith("blueprint:"):
        return BlueprintBot(*blueprint_args(spec))
    if spec.startswith("search:"):  # same form as blueprint:, plus an optional "#<iterations>"
        body, _, iters = spec.partition("#")
        return SearchBot(*blueprint_args(body), iterations=int(iters or 200))
    return BOTS[spec]()


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--a", required=True)
    p.add_argument("--b", required=True)
    p.add_argument("--deals", type=int, default=10000)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--threads", type=int, default=0, help="worker threads for C++ bots (0 = auto)")
    p.add_argument("--notify", metavar="CONFIG", help="also send the result to Telegram "
                   "(TELEGRAM_TOKEN / TELEGRAM_CHAT_ID from this config.env or the environment)")
    args = p.parse_args()
    r = play_mirrored(make_bot(args.a), make_bot(args.b), args.deals, args.seed, threads=args.threads)
    line = (f"{args.a} vs {args.b}: {r.bb_per_100:+.2f} ± {r.ci95:.2f} bb/100 "
            f"over {2 * r.deals} hands ({r.a_chips:+d} chips)")
    print(line, flush=True)
    if args.notify:
        Telegram.from_config(args.notify).send(f"match (seed {args.seed}): {line}")


if __name__ == "__main__":
    main()

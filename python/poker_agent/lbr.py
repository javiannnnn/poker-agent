"""Local best response (LBR): a lower bound on a bot's exploitability.

Implements Algorithm 1 of Lisy & Bowling 2017, "Equilibrium Approximation Quality of Current
No-Limit Poker Bots" (arXiv 1612.07547). LBR tracks the bot's exact range over all 1326 hole
combos by Bayes on the bot's own action probabilities. At each decision it picks the action
with the best expected value, assuming the hand is then checked down unless the bot folds
right away. LBR is a legal strategy, so its win rate lower-bounds how much the bot loses to a
best response. Each deal is played twice with seats swapped.

Variants follow the paper's names. --bets fcpa (fold, call, pot, all-in) and --rounds 3-4
(LBR check/calls preflop and on the flop, best-responds on the turn and river) is the
paper's cheap, strong setting: it measured Slumbot 2016 at 4020 +- 115 mbb/g there. Rounds
are 1-indexed like the paper (1 = preflop); preflop best response (rounds 1-4) isn't
supported because exact preflop rollouts are too slow.

Usage: python -m poker_agent.lbr --bot blueprint:<dir>@<abs>@<betting> --deals 2000 --seed 1
(--bot search:<dir>@<abs>@<betting>[#iterations] measures the river re-solving bot.)
"""
from __future__ import annotations

import argparse
import random
import statistics
from dataclasses import dataclass

from poker_agent import _pk
from poker_agent.bots import BlueprintBot, Observation
from poker_agent.match import BIG_BLIND, BOARD_LEN, make_bot
from poker_agent.notify import Telegram

COMBOS = _pk.combos()


@dataclass(frozen=True)
class LbrConfig:
    fractions: tuple[float, ...] = (1.0,)  # pot-fraction bets LBR considers
    allin: bool = True
    first_street: int = 2  # engine street (0 = preflop) where LBR starts best-responding
    bets: str = "fcpa"  # label for the bet set, as given on the command line

    @property
    def name(self) -> str:
        return f"LBR[{self.bets}, rounds {self.first_street + 1}-4]"


def parse_bets(text: str) -> tuple[tuple[float, ...], bool]:
    """"fc", "fcpa", or comma pot fractions with optional "a" (all-in), e.g. "0.5,1,a"."""
    if text == "fc":
        return (), False
    if text == "fcpa":
        return (1.0,), True
    parts = [p.strip() for p in text.split(",") if p.strip()]
    fracs = tuple(float(p) for p in parts if p != "a")
    if any(f <= 0 for f in fracs):
        raise ValueError("bet fractions must be positive")
    return fracs, "a" in parts


def parse_rounds(text: str) -> int:
    lo, hi = (int(x) for x in text.split("-"))
    if hi != 4 or lo not in (2, 3, 4):
        raise ValueError("rounds must be 2-4, 3-4 or 4-4 (preflop best response is not supported)")
    return lo - 1


class PolicyOpponent:
    """A blueprint bot: plays BlueprintBot.act, and exposes its per-combo action probabilities."""

    def __init__(self, bot: BlueprintBot):
        self.bot = bot

    def act(self, obs: Observation) -> str:
        return self.bot.act(obs)

    def range_probs(self, state, board: list[int], token: str) -> list[float]:
        return self.bot.policy.range_probs(state, board, token)


class FixedOpponent:
    """A bot whose action ignores its cards (checkcall, potbet): probability 1 for every combo."""

    def __init__(self, bot):
        self.bot = bot

    def act(self, obs: Observation) -> str:
        return self.bot.act(obs)

    def range_probs(self, state, board: list[int], token: str) -> list[float]:
        mine = self.bot.act(Observation(seat=state.to_act(), hole=[], board=board, state=state))
        p = 1.0 if mine == token else 0.0
        used = set(board)
        return [0.0 if a in used or b in used else p for a, b in COMBOS]


def masked(weights: list[float], cards: list[int]) -> list[float]:
    """Weights with combos sharing a card with `cards` zeroed, normalized to sum 1."""
    used = set(cards)
    w = [0.0 if a in used or b in used else x for x, (a, b) in zip(weights, COMBOS)]
    total = sum(w)
    if total <= 0:
        raise ValueError("opponent range is empty")
    return [x / total for x in w]


def copy_state(st):
    return _pk.parse_action_string(st.action_string())


def choose(st, hole: list[int], board: list[int], weights: list[float], opp, cfg: LbrConfig) -> str:
    """Algorithm 1: the action maximizing expected value against the range (fold = 0)."""
    legal = st.legal()
    me = st.to_act()
    mine, theirs = st.committed(me), st.committed(1 - me)
    pot, asked = mine + theirs, theirs - mine
    w = masked(weights, hole + board)
    wp = _pk.equity_vs_range(hole, board, w)
    passive = "k" if legal["check"] else "c"
    utils = {passive: wp * pot - (1 - wp) * asked}  # first: ties go to the passive action
    if legal["fold"]:
        utils["f"] = 0.0
    if legal["bet"]:
        tos = {_pk.bet_to_for_fraction(st, f) for f in cfg.fractions}
        if cfg.allin:
            tos.add(legal["max_to"])
        for to in sorted(tos):
            token = f"b{to}"
            after = copy_state(st)
            after.apply(token)
            fold = opp.range_probs(after, board, token="f") if after.legal()["fold"] else [0.0] * len(w)
            fp = sum(x * f for x, f in zip(w, fold))
            extra = to - st.street_committed(me) - legal["call_amount"]  # chips beyond a call
            u = fp * pot
            if fp < 1 - 1e-12:
                wp_cont = _pk.equity_vs_range(hole, board, [x * (1 - f) for x, f in zip(w, fold)])
                u += (1 - fp) * (wp_cont * (pot + extra) - (1 - wp_cont) * (asked + extra))
            utils[token] = u
    return max(utils, key=utils.get)


def play_hand(opp, cfg: LbrConfig, lbr_seat: int, cards: list[int]) -> int:
    """One hand with LBR in `lbr_seat` (0 = BB, 1 = SB); returns LBR's net chips."""
    holes = [cards[0:2], cards[2:4]]
    full_board = cards[4:9]
    hole = holes[lbr_seat]
    weights = masked([1.0] * len(COMBOS), hole)
    st = _pk.HandState()
    while not st.is_terminal():
        seat = st.to_act()
        board = full_board[: BOARD_LEN[st.street()]]
        if seat == lbr_seat:
            if st.street() >= cfg.first_street:
                token = choose(st, hole, board, weights, opp, cfg)
            else:
                token = "k" if st.legal()["check"] else "c"
        else:
            token = opp.act(Observation(seat=seat, hole=holes[seat], board=board, state=st))
            probs = opp.range_probs(st, board, token)
            weights = [x * p for x, p in zip(weights, probs)]
            total = sum(weights)
            if total <= 0:  # the bot's real hand took this action, so this is a bug
                raise RuntimeError(f"range emptied after {st.action_string()} {token}")
            weights = [x / total for x in weights]
        st.apply(token)
    return st.net_chips(lbr_seat, hole, holes[1 - lbr_seat], full_board)


@dataclass(frozen=True)
class LbrResult:
    deals: int
    chips: int
    bb_per_100: float
    ci95: float

    def line(self, name: str, bot: str) -> str:
        return (f"{name} vs {bot}: {self.bb_per_100:+.1f} ± {self.ci95:.1f} bb/100 "
                f"({self.bb_per_100 * 10:+.0f} ± {self.ci95 * 10:.0f} mbb/g) over {2 * self.deals} hands")


def summarize(pairs: list[int]) -> LbrResult:
    n = len(pairs)
    bb = [p / BIG_BLIND for p in pairs]
    per_hand = 100 / 2
    ci = 1.96 * statistics.stdev(bb) / n**0.5 * per_hand if n > 1 else float("inf")
    return LbrResult(n, sum(pairs), sum(bb) / (2 * n) * 100, ci)


_WORKER: tuple | None = None  # (opp, cfg) inherited by forked workers


def _deal_pair(cards: list[int]) -> int:
    opp, cfg = _WORKER
    return sum(play_hand(opp, cfg, seat, cards) for seat in (0, 1))


def run(opp, cfg: LbrConfig, deals: int, seed: int, progress=None, progress_every: int = 0,
        workers: int = 1) -> LbrResult:
    """Plays `deals` mirrored deals. workers > 1 forks processes after the bot is loaded, so
    they share its (read-only) memory; results are identical to workers=1."""
    global _WORKER
    rng = random.Random(seed)
    all_cards = [rng.sample(range(52), 9) for _ in range(deals)]
    _WORKER = (opp, cfg)
    pairs: list[int] = []

    def record(results) -> None:
        for p in results:
            pairs.append(p)
            n = len(pairs)
            if progress and progress_every and n % progress_every == 0 and n < deals:
                progress(summarize(pairs))

    if workers <= 1:
        record(_deal_pair(c) for c in all_cards)
    else:
        import multiprocessing as mp
        with mp.get_context("fork").Pool(workers) as pool:
            record(pool.imap(_deal_pair, all_cards, chunksize=4))
    return summarize(pairs)


def make_opponent(spec: str):
    bot = make_bot(spec)
    if isinstance(bot, BlueprintBot):
        return PolicyOpponent(bot)
    if spec in ("checkcall", "potbet"):
        return FixedOpponent(bot)
    raise SystemExit(f"LBR needs the bot's action probabilities; {spec!r} doesn't expose them")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bot", required=True, help="bot spec, as in match.py (blueprint:..., checkcall, potbet)")
    p.add_argument("--deals", type=int, default=1000, help="mirrored deals (2 hands each)")
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--bets", default="fcpa", help='"fc", "fcpa", or pot fractions like "0.5,1,a"')
    p.add_argument("--rounds", default="3-4", help="streets LBR best-responds on (paper numbering)")
    p.add_argument("--progress-every", type=int, default=0, help="print running totals every N deals")
    p.add_argument("--workers", type=int, default=1, help="processes (forked; share the bot's memory)")
    p.add_argument("--notify", metavar="CONFIG", help="also send the result to Telegram")
    args = p.parse_args()
    fracs, allin = parse_bets(args.bets)
    cfg = LbrConfig(fracs, allin, parse_rounds(args.rounds), args.bets)
    opp = make_opponent(args.bot)
    show = lambda r: print(f"  {r.line(cfg.name, args.bot)}", flush=True)  # noqa: E731
    r = run(opp, cfg, args.deals, args.seed, show, args.progress_every, args.workers)
    line = r.line(cfg.name, args.bot)
    print(line, flush=True)
    if args.notify:
        Telegram.from_config(args.notify).send(f"lbr (seed {args.seed}): {line}")


if __name__ == "__main__":
    main()

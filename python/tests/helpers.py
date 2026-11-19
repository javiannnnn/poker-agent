"""Shared test helpers."""

import random

from poker_agent import _pk


def random_legal_token(legal: dict, rng: random.Random) -> str:
    options = []
    if legal["fold"]:
        options.append("f")
    if legal["check"]:
        options.append("k")
    if legal["call"]:
        options.append("c")
    if legal["bet"]:
        options.append(f"b{rng.randint(legal['min_to'], legal['max_to'])}")
    return rng.choice(options)


def random_states(n: int, seed: int = 0):
    rng = random.Random(seed)
    states = []
    while len(states) < n:
        st = _pk.HandState()
        for _ in range(rng.randint(0, 8)):
            if st.is_terminal():
                break
            st.apply(random_legal_token(st.legal(), rng))
        if not st.is_terminal():
            states.append(st)
    return states

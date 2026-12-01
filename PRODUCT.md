# Product

<!-- impeccable:product-schema 1 -->

## Platform

web

## Stack

Next.js with React and TypeScript, paired with a local Python/C++ API or WebSocket backend in this repository.

## Users

Players testing and playing Heads-Up No-Limit Hold'em (1v1) against the trained poker bot, as well as developers/researchers inspecting the model's internal decision process.

## Product Purpose

Provide a playable web interface for humans to play Heads-Up No-Limit Hold'em against the trained poker bot once training completes, alongside an analysis view that exposes how the model arrives at its decisions.

## Positioning

Combines live 1v1 Heads-Up No-Limit Hold'em play against a custom-trained poker agent with transparent inspection of the model's internal decision-making process.

## Operating Context

- Runs locally against the repository's Python/C++ poker agent backend (API or WebSocket).
- Two core surfaces:
  1. **Play**: Live Heads-Up No-Limit Hold'em table (1v1 human vs. bot).
  2. **Analysis**: Inspection view showing the model's internal decision process (e.g., action probabilities, state evaluation, or reasoning trace).

## Capabilities and Constraints

- **Game format**: Heads-Up No-Limit Hold'em (1v1).
- **Backend integration**: Connects to a local Python/C++ API or WebSocket in this repo (exact endpoint/protocol to be wired as the bot finishes training).
- **No fabricated claims**: Do not invent benchmark win-rates, Elo ratings, or model architecture metrics that are not yet verified from the repo.

## Product Principles

1. **Clarity in the hand**: Table state, pot, stacks, hole cards, community cards, and legal actions must be immediately legible without clutter.
2. **Transparent AI**: The analysis surface should make the bot's internal decision process inspectable rather than a black box.
3. **Responsive local play**: Fast, tactile turn-by-turn interaction over local API/WebSocket.

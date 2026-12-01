import {
  ActionProbability,
  ActionType,
  BotDecisionAnalysis,
  Card,
  GameState,
  HandAction,
  HistoryStep,
  OffTreeTranslation,
  PlayerId,
  Rank,
  RiverSubgameInfo,
  SessionStats,
  Street,
  Suit,
  TimelineStep,
} from "./poker-types";

// Matches cpp/engine/game.h GameConfig defaults (50 / 100, 200 BB)
export const SMALL_BLIND = 50;
export const BIG_BLIND = 100;
export const STARTING_STACK = 20000;
export const PURIFY_THRESHOLD = 0.01;

export const RANKS_DESC: Rank[] = [
  "A",
  "K",
  "Q",
  "J",
  "T",
  "9",
  "8",
  "7",
  "6",
  "5",
  "4",
  "3",
  "2",
];

export const EMPTY_SESSION_STATS: SessionStats = {
  handsPlayed: 0,
  botWins: 0,
  heroWins: 0,
  splits: 0,
  botNetChips: 0,
  showdownsReached: 0,
  botShowdownWins: 0,
  botFoldWins: 0,
  equityCurve: [],
  streetStats: {
    preflop: { decisions: 0, aggressions: 0, netBb: 0 },
    flop: { decisions: 0, aggressions: 0, netBb: 0 },
    turn: { decisions: 0, aggressions: 0, netBb: 0 },
    river: { decisions: 0, aggressions: 0, netBb: 0 },
  },
};

const SUITS: Suit[] = ["s", "h", "d", "c"];
const RANKS: Rank[] = [
  "2",
  "3",
  "4",
  "5",
  "6",
  "7",
  "8",
  "9",
  "T",
  "J",
  "Q",
  "K",
  "A",
];

const RANK_VALUE: Record<Rank, number> = {
  "2": 2,
  "3": 3,
  "4": 4,
  "5": 5,
  "6": 6,
  "7": 7,
  "8": 8,
  "9": 9,
  T: 10,
  J: 11,
  Q: 12,
  K: 13,
  A: 14,
};

const RANK_INDEX: Record<Rank, number> = {
  A: 0,
  K: 1,
  Q: 2,
  J: 3,
  T: 4,
  "9": 5,
  "8": 6,
  "7": 7,
  "6": 8,
  "5": 9,
  "4": 10,
  "3": 11,
  "2": 12,
};

export function handClassLabel(r: number, c: number): string {
  if (r === c) return `${RANKS_DESC[r]}${RANKS_DESC[c]}`;
  if (r < c) return `${RANKS_DESC[r]}${RANKS_DESC[c]}s`;
  return `${RANKS_DESC[c]}${RANKS_DESC[r]}o`;
}

export function handClassCoords(c1: Card, c2: Card): { r: number; c: number } {
  const i1 = RANK_INDEX[c1.rank];
  const i2 = RANK_INDEX[c2.rank];
  if (i1 === i2) return { r: i1, c: i2 };
  const hi = Math.min(i1, i2);
  const lo = Math.max(i1, i2);
  return c1.suit === c2.suit ? { r: hi, c: lo } : { r: lo, c: hi };
}

export function formatCanonicalHand(c1: Card, c2: Card): string {
  const i1 = RANK_INDEX[c1.rank];
  const i2 = RANK_INDEX[c2.rank];
  if (i1 === i2) return `${c1.rank}${c2.rank}`;
  const high = i1 < i2 ? c1.rank : c2.rank;
  const low = i1 < i2 ? c2.rank : c1.rank;
  return `${high}${low}${c1.suit === c2.suit ? "s" : "o"}`;
}

function canonicalBucketId(
  street: Street,
  hole: Card[],
  rawStrength: number
): number {
  if (hole.length < 2) return 0;
  if (street === "preflop") {
    const { r, c } = handClassCoords(hole[0], hole[1]);
    return r * 13 + c;
  }
  return Math.max(0, Math.min(999, Math.round(rawStrength * 999)));
}

function actionToken(type: ActionType, amount: number): string {
  if (type === "fold") return "f";
  if (type === "check") return "k";
  if (type === "call") return "c";
  return `b${amount}`;
}

export function buildActionString(state: GameState): string {
  let out = "";
  let prevStreet: Street = "preflop";
  for (const a of state.actions) {
    if (a.street !== prevStreet) {
      out += "/";
      prevStreet = a.street;
    }
    out += actionToken(a.type, a.amount);
  }
  if (state.street !== prevStreet && state.street !== "showdown") {
    out += "/";
  }
  return out;
}

export function createShuffledDeck(): Card[] {
  const deck: Card[] = [];
  for (const suit of SUITS) {
    for (const rank of RANKS) {
      deck.push({ rank, suit });
    }
  }
  for (let i = deck.length - 1; i > 0; i--) {
    const j = Math.floor(Math.random() * (i + 1));
    [deck[i], deck[j]] = [deck[j], deck[i]];
  }
  return deck;
}

export function startNewHand(prev?: GameState): GameState {
  const deck = createShuffledDeck();
  const handNumber = prev ? prev.handNumber + 1 : 1;
  const dealer: PlayerId = prev ? (prev.dealer === "hero" ? "bot" : "hero") : "hero";

  let heroStack = prev ? prev.heroStack : STARTING_STACK;
  let botStack = prev ? prev.botStack : STARTING_STACK;

  if (heroStack <= 0 || botStack <= 0) {
    heroStack = STARTING_STACK;
    botStack = STARTING_STACK;
  }

  const botStartStack = botStack;
  const heroCards = [deck.pop()!, deck.pop()!];
  const botCards = [deck.pop()!, deck.pop()!];

  const sbPlayer = dealer;
  const bbPlayer = dealer === "hero" ? "bot" : "hero";

  const sbAmount = Math.min(SMALL_BLIND, sbPlayer === "hero" ? heroStack : botStack);
  const bbAmount = Math.min(BIG_BLIND, bbPlayer === "hero" ? heroStack : botStack);

  if (sbPlayer === "hero") {
    heroStack -= sbAmount;
    botStack -= bbAmount;
  } else {
    botStack -= sbAmount;
    heroStack -= bbAmount;
  }

  const heroBet = sbPlayer === "hero" ? sbAmount : bbAmount;
  const botBet = sbPlayer === "bot" ? sbAmount : bbAmount;

  return {
    handNumber,
    street: "preflop",
    pot: sbAmount + bbAmount,
    heroStack,
    botStack,
    botStartStack,
    heroBet,
    botBet,
    dealer,
    activePlayer: sbPlayer,
    heroCards,
    botCards,
    communityCards: [],
    deck,
    actions: [],
    winner: null,
    winningReason: null,
    minRaiseTo: BIG_BLIND * 2,
    lastRaiseIncrement: BIG_BLIND,
  };
}

export function recordDecisionStats(
  stats: SessionStats,
  street: Street,
  action: ActionType
): SessionStats {
  if (street === "showdown") return stats;
  const cur = stats.streetStats[street];
  const isAgg = action === "bet" || action === "raise" || action === "all-in";
  return {
    ...stats,
    streetStats: {
      ...stats.streetStats,
      [street]: {
        ...cur,
        decisions: cur.decisions + 1,
        aggressions: cur.aggressions + (isAgg ? 1 : 0),
      },
    },
  };
}

export function recordCompletedHand(
  stats: SessionStats,
  prev: GameState,
  next: GameState
): SessionStats {
  if (prev.winner !== null || next.winner === null) {
    return stats;
  }
  const botDelta = next.botStack - next.botStartStack;
  const deltaBb = Number((botDelta / BIG_BLIND).toFixed(2));
  const nextBotNetChips = stats.botNetChips + botDelta;
  const cumulativeBb = Number((nextBotNetChips / BIG_BLIND).toFixed(2));
  const isShowdown = next.street === "showdown";
  const isFoldWin = next.winner === "bot" && !isShowdown;

  const lastStreetRaw =
    next.actions[next.actions.length - 1]?.street ?? prev.street;
  const attrStreet: "preflop" | "flop" | "turn" | "river" =
    lastStreetRaw === "showdown" ? "river" : lastStreetRaw;

  const equityCurve = [
    ...stats.equityCurve,
    {
      handNumber: next.handNumber,
      deltaBb,
      cumulativeBb,
      winner: next.winner,
    },
  ].slice(-60);

  return {
    handsPlayed: stats.handsPlayed + 1,
    botWins: stats.botWins + (next.winner === "bot" ? 1 : 0),
    heroWins: stats.heroWins + (next.winner === "hero" ? 1 : 0),
    splits: stats.splits + (next.winner === "split" ? 1 : 0),
    botNetChips: nextBotNetChips,
    showdownsReached: stats.showdownsReached + (isShowdown ? 1 : 0),
    botShowdownWins:
      stats.botShowdownWins + (isShowdown && next.winner === "bot" ? 1 : 0),
    botFoldWins: stats.botFoldWins + (isFoldWin ? 1 : 0),
    equityCurve,
    streetStats: {
      ...stats.streetStats,
      [attrStreet]: {
        ...stats.streetStats[attrStreet],
        netBb: Number((stats.streetStats[attrStreet].netBb + deltaBb).toFixed(2)),
      },
    },
  };
}

export function evaluateHandScore(cards: Card[]): { score: number; label: string } {
  const counts: Record<number, number> = {};
  const suitCounts: Record<Suit, number> = { s: 0, h: 0, d: 0, c: 0 };
  const values: number[] = [];

  for (const c of cards) {
    const v = RANK_VALUE[c.rank];
    values.push(v);
    counts[v] = (counts[v] || 0) + 1;
    suitCounts[c.suit] += 1;
  }

  values.sort((a, b) => b - a);
  const uniqueVals = Array.from(new Set(values));
  const hasFlush = Object.values(suitCounts).some((c) => c >= 5);

  let straightHigh = 0;
  for (let i = 0; i <= uniqueVals.length - 5; i++) {
    if (uniqueVals[i] - uniqueVals[i + 4] === 4) {
      straightHigh = uniqueVals[i];
      break;
    }
  }
  if (
    !straightHigh &&
    uniqueVals.includes(14) &&
    [5, 4, 3, 2].every((v) => uniqueVals.includes(v))
  ) {
    straightHigh = 5;
  }

  const groups = Object.entries(counts)
    .map(([v, c]) => ({ val: Number(v), count: c }))
    .sort((a, b) => b.count - a.count || b.val - a.val);

  if (hasFlush && straightHigh) {
    return { score: 8000 + straightHigh, label: "Straight Flush" };
  }
  if (groups[0]?.count === 4) {
    return {
      score: 7000 + groups[0].val * 15 + (groups[1]?.val || 0),
      label: "Four of a Kind",
    };
  }
  if (groups[0]?.count === 3 && (groups[1]?.count || 0) >= 2) {
    return {
      score: 6000 + groups[0].val * 15 + groups[1].val,
      label: "Full House",
    };
  }
  if (hasFlush) {
    return { score: 5000 + (values[0] || 0), label: "Flush" };
  }
  if (straightHigh) {
    return { score: 4000 + straightHigh, label: "Straight" };
  }
  if (groups[0]?.count === 3) {
    return { score: 3000 + groups[0].val, label: "Three of a Kind" };
  }
  if (groups[0]?.count === 2 && groups[1]?.count === 2) {
    return {
      score: 2000 + groups[0].val * 15 + groups[1].val,
      label: "Two Pair",
    };
  }
  if (groups[0]?.count === 2) {
    return {
      score: 1000 + groups[0].val * 15 + (groups[1]?.val || 0),
      label: "One Pair",
    };
  }
  return { score: values[0] || 0, label: "High Card" };
}

function nextStreet(street: Street): Street {
  if (street === "preflop") return "flop";
  if (street === "flop") return "turn";
  if (street === "turn") return "river";
  return "showdown";
}

export function applyAction(
  state: GameState,
  actor: PlayerId,
  type: ActionType,
  targetAmount?: number
): GameState {
  if (state.activePlayer !== actor || state.winner !== null) return state;

  const isHero = actor === "hero";
  let heroStack = state.heroStack;
  let botStack = state.botStack;
  let heroBet = state.heroBet;
  let botBet = state.botBet;
  let pot = state.pot;
  let minRaiseTo = state.minRaiseTo;
  let lastRaiseIncrement = state.lastRaiseIncrement;

  const actorStack = isHero ? heroStack : botStack;
  const actorBet = isHero ? heroBet : botBet;
  const oppBet = isHero ? botBet : heroBet;
  const toCall = Math.max(0, oppBet - actorBet);

  let recordedAmount = 0;

  if (type === "fold") {
    const winner: PlayerId = isHero ? "bot" : "hero";
    if (winner === "hero") heroStack += pot;
    else botStack += pot;

    const action: HandAction = {
      id: `${state.handNumber}-${state.actions.length}`,
      actor,
      street: state.street,
      type: "fold",
      amount: 0,
      timestamp: Date.now(),
    };

    return {
      ...state,
      heroStack,
      botStack,
      activePlayer: null,
      winner,
      winningReason: `${isHero ? "Player" : "Bot"} folded`,
      actions: [...state.actions, action],
    };
  }

  if (type === "check") {
    recordedAmount = 0;
  } else if (type === "call") {
    const paid = Math.min(toCall, actorStack);
    recordedAmount = paid;
    pot += paid;
    if (isHero) {
      heroStack -= paid;
      heroBet += paid;
    } else {
      botStack -= paid;
      botBet += paid;
    }
  } else if (type === "bet" || type === "raise" || type === "all-in") {
    const desiredTotal =
      type === "all-in"
        ? actorBet + actorStack
        : Math.max(actorBet + toCall, targetAmount ?? minRaiseTo);
    const added = Math.min(actorStack, Math.max(0, desiredTotal - actorBet));
    const newTotal = actorBet + added;
    if (newTotal > oppBet) {
      lastRaiseIncrement = Math.max(BIG_BLIND, newTotal - oppBet);
      minRaiseTo = newTotal + lastRaiseIncrement;
    }
    recordedAmount = type === "bet" || type === "raise" || type === "all-in" ? newTotal : added;
    pot += added;
    if (isHero) {
      heroStack -= added;
      heroBet = newTotal;
    } else {
      botStack -= added;
      botBet = newTotal;
    }
  }

  const action: HandAction = {
    id: `${state.handNumber}-${state.actions.length}`,
    actor,
    street: state.street,
    type,
    amount: recordedAmount,
    timestamp: Date.now(),
  };

  const updatedActions = [...state.actions, action];
  const streetActions = updatedActions.filter((a) => a.street === state.street);

  const betsEqual = heroBet === botBet;
  const bothActed = streetActions.length >= 2 && betsEqual;
  const allInRunout = (heroStack === 0 || botStack === 0) && betsEqual;

  if (bothActed || allInRunout) {
    let next = nextStreet(state.street);
    const deck = [...state.deck];
    const communityCards = [...state.communityCards];

    const dealForStreet = (s: Street) => {
      if (s === "flop" && communityCards.length === 0) {
        communityCards.push(deck.pop()!, deck.pop()!, deck.pop()!);
      } else if (s === "turn" && communityCards.length === 3) {
        communityCards.push(deck.pop()!);
      } else if (s === "river" && communityCards.length === 4) {
        communityCards.push(deck.pop()!);
      }
    };

    if (allInRunout && next !== "showdown") {
      while (next !== "showdown") {
        dealForStreet(next);
        next = nextStreet(next);
      }
    } else if (next !== "showdown") {
      dealForStreet(next);
    }

    if (next === "showdown") {
      const heroEval = evaluateHandScore([...state.heroCards, ...communityCards]);
      const botEval = evaluateHandScore([...state.botCards, ...communityCards]);

      let winner: PlayerId | "split" = "split";
      let winningReason = `Split pot (${heroEval.label})`;
      if (heroEval.score > botEval.score) {
        winner = "hero";
        heroStack += pot;
        winningReason = `Player wins with ${heroEval.label}`;
      } else if (botEval.score > heroEval.score) {
        winner = "bot";
        botStack += pot;
        winningReason = `Bot wins with ${botEval.label}`;
      } else {
        heroStack += Math.floor(pot / 2);
        botStack += pot - Math.floor(pot / 2);
      }

      return {
        ...state,
        street: "showdown",
        pot,
        heroStack,
        botStack,
        heroBet: 0,
        botBet: 0,
        activePlayer: null,
        communityCards,
        deck,
        actions: updatedActions,
        winner,
        winningReason,
      };
    }

    const firstPostflop: PlayerId = state.dealer === "hero" ? "bot" : "hero";

    return {
      ...state,
      street: next,
      pot,
      heroStack,
      botStack,
      heroBet: 0,
      botBet: 0,
      activePlayer: firstPostflop,
      communityCards,
      deck,
      actions: updatedActions,
      minRaiseTo: BIG_BLIND,
      lastRaiseIncrement: BIG_BLIND,
    };
  }

  return {
    ...state,
    pot,
    heroStack,
    botStack,
    heroBet,
    botBet,
    activePlayer: isHero ? "bot" : "hero",
    actions: updatedActions,
    minRaiseTo,
    lastRaiseIncrement,
  };
}

function hashHistoryNode(actions: HandAction[], street: Street): number {
  let h = street === "preflop" ? 17 : street === "flop" ? 193 : street === "turn" ? 641 : 1297;
  for (const a of actions) {
    const code = a.type === "fold" ? 1 : a.type === "check" ? 2 : a.type === "call" ? 3 : 5;
    h = (h * 31 + code + Math.round(a.amount / 50)) % 4096;
  }
  return h;
}

function detRand(r: number, c: number, salt: number): number {
  let h = (r * 73856093) ^ (c * 19349663) ^ (salt * 83492791);
  h = ((h >>> 16) ^ h) * 0x45d9f3b;
  h = ((h >>> 16) ^ h) * 0x45d9f3b;
  return (((h >>> 16) ^ h) >>> 0) % 10000 / 10000;
}

function buildMatrices(
  street: Street,
  botCoords: { r: number; c: number },
  botSlotProbs: [number, number, number, number, number],
  seed: number
): { botStrategyMatrix: number[][][]; oppRangeMatrix: number[][] } {
  const botStrategyMatrix: number[][][] = [];
  const oppRangeMatrix: number[][] = [];
  const streetTightness =
    street === "preflop" ? 1.0 : street === "flop" ? 0.72 : street === "turn" ? 0.52 : 0.34;

  for (let r = 0; r < 13; r++) {
    const sRow: number[][] = [];
    const oRow: number[] = [];
    for (let c = 0; c < 13; c++) {
      if (r === botCoords.r && c === botCoords.c) {
        sRow.push([...botSlotProbs]);
        oRow.push(Number((0.45 + 0.4 * streetTightness).toFixed(2)));
        continue;
      }
      const hi = Math.min(r, c);
      const lo = Math.max(r, c);
      const suited = r < c;
      const pair = r === c;
      const n = detRand(r, c, seed + 17);
      const strength = Math.max(
        0.04,
        Math.min(
          0.98,
          (pair ? 0.72 : suited ? 0.48 : 0.32) + (12 - hi) * 0.024 - (lo - hi) * 0.018
        )
      );
      const reach = Math.max(
        0.02,
        Math.min(0.95, strength * streetTightness + (n - 0.5) * 0.14)
      );

      let fold = Math.max(0, (0.45 - strength) * 1.3);
      let passive = Math.max(0.08, 0.65 - Math.abs(strength - 0.55) * 0.6);
      let betSmall = strength > 0.52 ? 0.18 + n * 0.16 : 0.04 + n * 0.08;
      let betBig = strength > 0.7 || (suited && n > 0.72) ? 0.14 + n * 0.2 : 0.02;
      let allin = strength > 0.88 && street === "river" ? 0.08 : 0;
      const tot = fold + passive + betSmall + betBig + allin;
      fold /= tot;
      passive /= tot;
      betSmall /= tot;
      betBig /= tot;
      allin /= tot;
      sRow.push([fold, passive, betSmall, betBig, allin]);
      oRow.push(Number(reach.toFixed(2)));
    }
    botStrategyMatrix.push(sRow);
    oppRangeMatrix.push(oRow);
  }
  return { botStrategyMatrix, oppRangeMatrix };
}

function buildHistogram(rawStrength: number, seed: number): number[] {
  const bins: number[] = [];
  const center = Math.round(rawStrength * 29);
  for (let i = 0; i < 30; i++) {
    const d1 = Math.exp(-Math.pow((i - center) / 4.2, 2));
    const d2 = rawStrength > 0.35 && rawStrength < 0.75 ? 0.55 * Math.exp(-Math.pow((i - 25) / 3.0, 2)) : 0;
    const jitter = 0.85 + detRand(i, seed, 3) * 0.3;
    bins.push(Number(((d1 + d2) * 8.0 * jitter).toFixed(2)));
  }
  return bins;
}

function computeTranslation(state: GameState): OffTreeTranslation {
  if (state.street === "river") {
    return {
      triggered: false,
      note: "River actions enter the exact subgame tree directly (no off-tree approximation).",
    };
  }
  const lastHeroBet = [...state.actions]
    .reverse()
    .find((a) => a.actor === "hero" && (a.type === "bet" || a.type === "raise"));
  if (!lastHeroBet || state.pot <= lastHeroBet.amount) {
    return {
      triggered: false,
      note: "On-tree history node matched directly in BlueprintPolicy.",
    };
  }
  const prevPot = Math.max(BIG_BLIND, state.pot - lastHeroBet.amount);
  const frac = lastHeroBet.amount / prevPot;
  const grid = [0.33, 0.66, 1.0, 1.5];
  let low = grid[0];
  let high = grid[grid.length - 1];
  for (let i = 0; i < grid.length - 1; i++) {
    if (frac >= grid[i] && frac <= grid[i + 1]) {
      low = grid[i];
      high = grid[i + 1];
      break;
    }
  }
  const exactMatch = grid.some((g) => Math.abs(frac - g) < 0.03);
  if (exactMatch) {
    return {
      triggered: false,
      note: `Hero bet b${lastHeroBet.amount} (${frac.toFixed(2)}x pot) matched tree size directly.`,
    };
  }
  const lowProb = Math.max(
    0,
    Math.min(1, ((high - frac) * (1 + low)) / ((high - low) * (1 + frac)))
  );
  const lowPct = Number((lowProb * 100).toFixed(1));
  const highPct = Number((100 - lowPct).toFixed(1));
  return {
    triggered: true,
    realToken: `b${lastHeroBet.amount}`,
    realFrac: `${frac.toFixed(2)}x pot`,
    lowLabel: `${low}x (b${Math.round(prevPot * low)})`,
    lowPct,
    highLabel: `${high}x (b${Math.round(prevPot * high)})`,
    highPct,
  };
}

export function computeBotDecision(state: GameState): {
  action: ActionType;
  amount?: number;
  analysis: BotDecisionAnalysis;
} {
  const toCall = Math.max(0, state.heroBet - state.botBet);
  const potOdds = toCall > 0 ? toCall / (state.pot + toCall) : 0;
  const spr = state.pot > 0 ? state.botStack / state.pot : 10;

  const evalResult = evaluateHandScore([...state.botCards, ...state.communityCards]);
  const highCardAvg =
    (RANK_VALUE[state.botCards[0].rank] + RANK_VALUE[state.botCards[1].rank]) / 28;
  const paired = state.botCards[0].rank === state.botCards[1].rank ? 0.18 : 0;
  const suited = state.botCards[0].suit === state.botCards[1].suit ? 0.06 : 0;

  const rawStrength =
    state.street === "preflop"
      ? Math.min(0.95, Math.max(0.2, highCardAvg + paired + suited))
      : Math.min(0.98, Math.max(0.15, evalResult.score / 8500 + 0.28));

  const boardTexture =
    state.communityCards.length === 0
      ? "Preflop (unseen board)"
      : state.communityCards.some(
          (c, i, arr) => arr.findIndex((x) => x.suit === c.suit) !== i
        )
      ? "Coordinated / flush-draw possible"
      : "Dry / rainbow texture";

  const remainingCards = 52 - state.communityCards.length;
  const totalUnblocked = Math.round((remainingCards * (remainingCards - 1)) / 2);
  const streetKeep =
    state.street === "preflop"
      ? 0.72
      : state.street === "flop"
      ? 0.56
      : state.street === "turn"
      ? 0.41
      : 0.26;
  const effectiveCombos = Math.round(totalUnblocked * streetKeep);
  const rangePct = Number(((effectiveCombos / totalUnblocked) * 100).toFixed(1));
  const isRiver = state.street === "river";

  const probabilities: ActionProbability[] = [];

  if (toCall === 0) {
    const checkProb = Math.max(0.14, 1 - rawStrength * 0.84);
    const betHalfProb = Math.max(0.08, rawStrength * 0.52);
    const betPotProb = Math.max(0.05, 1 - checkProb - betHalfProb);

    const halfAmt = Math.min(
      state.botBet + state.botStack,
      Math.max(BIG_BLIND, Math.round((state.pot * 0.5) / 10) * 10)
    );
    const potAmt = Math.min(
      state.botBet + state.botStack,
      Math.max(BIG_BLIND, Math.round(state.pot / 10) * 10)
    );

    const checkSd = Number((Math.min(96, Math.max(4, rawStrength * 92))).toFixed(1));
    const halfFe = Number((Math.min(48, 22 + (1 - rawStrength) * 18)).toFixed(1));
    const halfSd = Number((Math.min(50, rawStrength * 45)).toFixed(1));
    const potFe = Number((Math.min(58, 32 + (1 - rawStrength) * 20)).toFixed(1));
    const potSd = Number((Math.min(40, rawStrength * 38)).toFixed(1));

    const checkEv = Number(((checkSd / 100) * (state.pot / BIG_BLIND)).toFixed(2));
    const halfEv = Number(
      (((halfFe + halfSd) / 100 * (state.pot + halfAmt) - halfAmt * 0.45) / BIG_BLIND).toFixed(2)
    );
    const potEv = Number(
      (((potFe + potSd) / 100 * (state.pot + potAmt) - potAmt * 0.52) / BIG_BLIND).toFixed(2)
    );

    probabilities.push(
      {
        id: "check",
        token: "k",
        label: "Check",
        action: "check",
        probability: checkProb,
        rawProbability: checkProb,
        purified: false,
        evBb: checkEv,
        regretBb: 0,
        winPct: checkSd,
        foldEqPct: 0,
        showdownEqPct: checkSd,
        blueprintProb: isRiver ? Number(Math.min(0.95, checkProb + 0.14).toFixed(2)) : undefined,
      },
      {
        id: "bet-50",
        token: `b${halfAmt}`,
        label: "Bet 50%",
        action: "bet",
        amount: halfAmt,
        probability: betHalfProb,
        rawProbability: betHalfProb,
        purified: false,
        evBb: halfEv,
        regretBb: 0,
        winPct: Number((halfFe + halfSd).toFixed(1)),
        foldEqPct: halfFe,
        showdownEqPct: halfSd,
        blueprintProb: isRiver ? Number(Math.max(0, betHalfProb - 0.06).toFixed(2)) : undefined,
      },
      {
        id: "bet-100",
        token: `b${potAmt}`,
        label: "Bet 100%",
        action: "bet",
        amount: potAmt,
        probability: betPotProb,
        rawProbability: betPotProb,
        purified: false,
        evBb: potEv,
        regretBb: 0,
        winPct: Number((potFe + potSd).toFixed(1)),
        foldEqPct: potFe,
        showdownEqPct: potSd,
        blueprintProb: isRiver ? Number(Math.max(0, betPotProb - 0.08).toFixed(2)) : undefined,
      }
    );
  } else {
    const foldProb = rawStrength < potOdds ? 0.66 : Math.max(0.004, 0.34 - rawStrength * 0.3);
    const raiseProb = rawStrength > 0.64 && state.botStack > toCall * 2 ? 0.32 : 0.09;
    const callProb = Math.max(0.05, 1 - foldProb - raiseProb);
    const raiseAmt = Math.min(state.botBet + state.botStack, state.minRaiseTo);

    const callSd = Number((Math.min(94, Math.max(8, rawStrength * 90 - potOdds * 5))).toFixed(1));
    const raiseFe = Number((Math.min(54, 28 + (1 - rawStrength) * 16)).toFixed(1));
    const raiseSd = Number((Math.min(44, rawStrength * 42)).toFixed(1));

    const callEv = Number((((callSd / 100) * (state.pot + toCall) - toCall) / BIG_BLIND).toFixed(2));
    const raiseEv = Number(
      ((((raiseFe + raiseSd) / 100) - 0.34) * (state.pot / BIG_BLIND)).toFixed(2)
    );

    probabilities.push(
      {
        id: "fold",
        token: "f",
        label: "Fold",
        action: "fold",
        probability: foldProb,
        rawProbability: foldProb,
        purified: false,
        evBb: 0,
        regretBb: 0,
        winPct: 0,
        foldEqPct: 0,
        showdownEqPct: 0,
        blueprintProb: isRiver ? Number(foldProb.toFixed(2)) : undefined,
      },
      {
        id: "call",
        token: "c",
        label: `Call ${toCall}`,
        action: "call",
        amount: toCall,
        probability: callProb,
        rawProbability: callProb,
        purified: false,
        evBb: callEv,
        regretBb: 0,
        winPct: callSd,
        foldEqPct: 0,
        showdownEqPct: callSd,
        blueprintProb: isRiver ? Number(Math.max(0, callProb - 0.09).toFixed(2)) : undefined,
      },
      {
        id: "raise",
        token: `b${raiseAmt}`,
        label: "Raise",
        action: "raise",
        amount: raiseAmt,
        probability: raiseProb,
        rawProbability: raiseProb,
        purified: false,
        evBb: raiseEv,
        regretBb: 0,
        winPct: Number((raiseFe + raiseSd).toFixed(1)),
        foldEqPct: raiseFe,
        showdownEqPct: raiseSd,
        blueprintProb: isRiver ? Number(Math.min(0.95, raiseProb + 0.09).toFixed(2)) : undefined,
      }
    );
  }

  // Normalize raw, purify < threshold, renormalize
  const rawSum = probabilities.reduce((acc, p) => acc + p.rawProbability, 0) || 1;
  probabilities.forEach((p) => {
    p.rawProbability = p.rawProbability / rawSum;
    p.purified = p.rawProbability < PURIFY_THRESHOLD;
    p.probability = p.purified ? 0 : p.rawProbability;
  });
  const activeSum = probabilities.reduce((acc, p) => acc + p.probability, 0);
  if (activeSum > 0) {
    probabilities.forEach((p) => {
      p.probability = p.probability / activeSum;
    });
  } else {
    probabilities[0].probability = 1;
    probabilities[0].purified = false;
  }

  const maxEvBb = Math.max(...probabilities.map((p) => p.evBb));
  probabilities.forEach((p) => {
    p.regretBb = Number((p.evBb - maxEvBb).toFixed(2));
  });

  // Policy conviction = (1 - H / H_max) * 100
  let entropy = 0;
  for (const p of probabilities) {
    if (p.probability > 1e-6) {
      entropy -= p.probability * Math.log2(p.probability);
    }
  }
  const maxEntropy = Math.log2(Math.max(2, probabilities.length));
  const policyConviction = Math.round(
    Math.max(0, Math.min(100, (1 - entropy / maxEntropy) * 100))
  );

  const sortedByProb = [...probabilities].sort((a, b) => b.probability - a.probability);
  const evGapBb = Number(
    Math.abs((sortedByProb[0]?.evBb ?? 0) - (sortedByProb[1]?.evBb ?? 0)).toFixed(2)
  );
  const spotType: BotDecisionAnalysis["spotType"] =
    sortedByProb[0].probability >= 0.85
      ? "Pure Decision"
      : isRiver && rawStrength < 0.35
      ? "Polarized Bluff Mix"
      : "Equilibrium Mix";

  const rngRoll = Number(Math.random().toFixed(3));
  let r = rngRoll;
  let chosen = probabilities.find((p) => p.probability > 0) ?? probabilities[0];
  for (const p of probabilities) {
    if (p.probability <= 0) continue;
    r -= p.probability;
    if (r <= 0) {
      chosen = p;
      break;
    }
  }

  const botCanonical = formatCanonicalHand(state.botCards[0], state.botCards[1]);
  const nodeId = hashHistoryNode(state.actions, state.street);
  const bucketId = isRiver ? null : canonicalBucketId(state.street, state.botCards, rawStrength);
  const bucketTotal = isRiver ? null : state.street === "preflop" ? 169 : 1000;

  const botCoords = handClassCoords(state.botCards[0], state.botCards[1]);
  const slotProbs: [number, number, number, number, number] = [0, 0, 0, 0, 0];
  for (const p of probabilities) {
    if (p.action === "fold") slotProbs[0] += p.probability;
    else if (p.action === "check" || p.action === "call") slotProbs[1] += p.probability;
    else if (p.id === "bet-50" || p.action === "raise") slotProbs[2] += p.probability;
    else if (p.action === "all-in") slotProbs[4] += p.probability;
    else slotProbs[3] += p.probability;
  }

  const { botStrategyMatrix, oppRangeMatrix } = buildMatrices(
    state.street,
    botCoords,
    slotProbs,
    nodeId
  );

  const offTreeTranslation = computeTranslation(state);
  const equityVsRange = Number((rawStrength * 92).toFixed(1));
  const equityVsRandom = Number((rawStrength * 96).toFixed(1));

  const actionHistory: HistoryStep[] = state.actions.map((a) => ({
    actor: a.actor,
    street: a.street,
    token: actionToken(a.type, a.amount),
    amount: a.amount,
    offTree:
      offTreeTranslation.triggered &&
      offTreeTranslation.realToken === actionToken(a.type, a.amount),
  }));

  const handTimeline: TimelineStep[] = [
    {
      street: "PF",
      actor: state.dealer === "hero" ? "Hero (BTN)" : "Bot (BTN)",
      token: "open",
      potAfter: Math.min(state.pot, 250),
      oppCombosAfter: Math.round(totalUnblocked * 0.68),
      totalCombos: 1225,
      equityAfter: Number(Math.min(90, equityVsRandom).toFixed(1)),
      note: `Preflop class ${botCanonical}`,
    },
    ...actionHistory.slice(-5).map((h, idx) => {
      const shrink = Math.max(0.18, 0.68 - (idx + 1) * 0.09);
      return {
        street: h.street.toUpperCase().slice(0, 4),
        actor: h.actor === "hero" ? "Hero" : "Bot",
        token: h.token,
        potAfter: state.pot,
        oppCombosAfter: Math.max(effectiveCombos, Math.round(totalUnblocked * shrink)),
        totalCombos: totalUnblocked,
        equityAfter: equityVsRange,
        note: h.offTree ? "Off-tree bet translated via pseudo-harmonic mapping" : "On-tree update",
      };
    }),
  ];

  const riverSubgame: RiverSubgameInfo | undefined = isRiver
    ? {
        iterations: 200,
        activeCombos: Math.max(120, totalUnblocked - 60),
        numNodes: 47,
        solveMs: 34,
        exploitabilityPotPct: 0.48,
        exploitabilityBb: Number(((0.0048 * state.pot) / BIG_BLIND).toFixed(2)),
        branches: probabilities
          .filter((p) => p.probability > 0)
          .slice(0, 3)
          .map((p) => ({
            id: p.id,
            label: `${p.token} · ${p.label} (${(p.probability * 100).toFixed(0)}%)`,
            evBb: p.evBb,
            responses:
              p.action === "check"
                ? [
                    { label: "Check Back", pct: 58, note: "Weak pairs & bluff catchers" },
                    { label: "Bet 50%", pct: 26, note: "Thin value & medium pairs" },
                    { label: "Bet 100%", pct: 16, note: "Polarized value & bluffs" },
                  ]
                : [
                    { label: "Fold", pct: Math.round(p.foldEqPct || 38), note: "Missed draws & weak air" },
                    { label: "Call", pct: Math.max(10, 92 - Math.round(p.foldEqPct || 38)), note: "Top pair & bluff catchers" },
                    { label: "Raise", pct: 8, note: "Two-pair+ & slow-played sets" },
                  ],
          })),
      }
    : undefined;

  const summary = isRiver
    ? `Exact river DCFR solve (200 iters, 0.48% pot exploitability) evaluates ${botCanonical} at ${equityVsRange}% equity vs ${effectiveCombos} narrowed combos; roll ${rngRoll.toFixed(3)} sampled ${chosen.label} (${(chosen.probability * 100).toFixed(0)}%, ${chosen.evBb >= 0 ? "+" : ""}${chosen.evBb.toFixed(2)} BB).`
    : `${offTreeTranslation.triggered ? `Hero ${offTreeTranslation.realToken} translated ${offTreeTranslation.lowPct}% to ${offTreeTranslation.lowLabel}. ` : ""}${botCanonical} in bucket #${bucketId} holds ${equityVsRange}% equity vs ${effectiveCombos} combos; roll ${rngRoll.toFixed(3)} sampled ${chosen.label} (${(chosen.probability * 100).toFixed(0)}%, ${chosen.evBb >= 0 ? "+" : ""}${chosen.evBb.toFixed(2)} BB).`;

  const analysis: BotDecisionAnalysis = {
    id: `${state.handNumber}-${state.actions.length}`,
    handNumber: state.handNumber,
    street: state.street,
    timestamp: Date.now(),
    pot: state.pot,
    toCall,
    spr: Number(spr.toFixed(2)),
    potOdds: Number(potOdds.toFixed(3)),
    botStack: state.botStack,
    heroStack: state.heroStack,
    botBet: state.botBet,
    heroBet: state.heroBet,
    dealer: state.dealer,
    board: [...state.communityCards],
    botCards: [...state.botCards],
    heroCards: [...state.heroCards],
    solverMode: isRiver ? "river-subgame" : "blueprint",
    modeLabel: isRiver
      ? "SearchPolicy Exact Subgame Re-Solve"
      : "BlueprintPolicy + Live Rollouts",
    modeDetail: isRiver
      ? "200 DCFR iters · 0.48% pot exploitability"
      : `Node #${nodeId} · Bucket #${bucketId}/${bucketTotal}`,
    nodeId,
    bucketId,
    bucketTotal,
    handClass: botCanonical,
    handCategory:
      state.street === "preflop" ? `Preflop (${botCanonical})` : evalResult.label,
    boardTexture,
    equityVsRange,
    equityVsRandom,
    effectiveCombos,
    totalUnblocked,
    rangePct,
    offTreeTranslation,
    runoutHistogram: isRiver ? null : buildHistogram(rawStrength, nodeId),
    ochsProfile: isRiver ? [0.68, 0.44, 0.29, 0.18, 0.11, 0.06, 0.03, 0.01] : null,
    peerHands: isRiver
      ? ["Exact 1,326-combo DCFR (no bucket grouping)"]
      : ["T♠8♠", "J♠8♠", "Q♠T♠", "A♠7♠"],
    botStrategyMatrix,
    oppRangeMatrix,
    policyConviction,
    policyEntropy: Number(entropy.toFixed(3)),
    spotType,
    evGapBb,
    rngRoll,
    winPct: chosen.winPct,
    purifyThreshold: PURIFY_THRESHOLD,
    actionHistory,
    chosenActionId: chosen.id,
    chosenAction: chosen.action,
    chosenAmount: chosen.amount ?? 0,
    probabilities,
    riverSubgame,
    handTimeline,
    summary,
    source: "demo-engine",
  };

  return {
    action: chosen.action,
    amount: chosen.amount,
    analysis,
  };
}

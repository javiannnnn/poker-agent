export type Suit = "s" | "h" | "d" | "c";
export type Rank =
  | "2"
  | "3"
  | "4"
  | "5"
  | "6"
  | "7"
  | "8"
  | "9"
  | "T"
  | "J"
  | "Q"
  | "K"
  | "A";

export interface Card {
  rank: Rank;
  suit: Suit;
}

export type Street = "preflop" | "flop" | "turn" | "river" | "showdown";

export type PlayerId = "hero" | "bot";

export type ActionType = "fold" | "check" | "call" | "bet" | "raise" | "all-in";

export interface HandAction {
  id: string;
  actor: PlayerId;
  street: Street;
  type: ActionType;
  amount: number;
  timestamp: number;
}

export interface ActionProbability {
  id: string;
  token: string; // "f", "k", "c", "b<to>"
  label: string;
  action: ActionType;
  amount?: number;
  probability: number; // 0..1 post-purify sigma(a)
  rawProbability: number; // 0..1 pre-purify sigma(a)
  purified: boolean; // rawProbability < purify_threshold
  evBb: number; // rollout or exact river EV in BB
  regretBb: number; // evBb - maxEvBb
  winPct: number; // 0..100 total win % (foldEqPct + showdownEqPct)
  foldEqPct: number; // 0..100
  showdownEqPct: number; // 0..100
  blueprintProb?: number; // 0..1 on river for Blueprint vs Solver comparison
}

export interface HistoryStep {
  actor: PlayerId;
  street: Street;
  token: string;
  amount: number;
  offTree?: boolean;
}

export interface OffTreeTranslation {
  triggered: boolean;
  realToken?: string;
  realFrac?: string;
  lowLabel?: string;
  lowPct?: number;
  highLabel?: string;
  highPct?: number;
  note?: string;
}

export interface RiverBranchResponse {
  id: string;
  label: string;
  evBb: number;
  responses: {
    label: string;
    pct: number;
    note: string;
  }[];
}

export interface RiverSubgameInfo {
  iterations: number;
  activeCombos: number;
  numNodes: number;
  solveMs: number;
  exploitabilityPotPct: number;
  exploitabilityBb: number;
  branches: RiverBranchResponse[];
}

export interface TimelineStep {
  street: string;
  actor: string;
  token: string;
  potAfter: number;
  oppCombosAfter: number;
  totalCombos: number;
  equityAfter: number;
  note: string;
}

export interface HandEquityPoint {
  handNumber: number;
  deltaBb: number;
  cumulativeBb: number;
  winner: PlayerId | "split";
}

export interface StreetAggregate {
  decisions: number;
  aggressions: number;
  netBb: number;
}

export interface SessionStats {
  handsPlayed: number;
  botWins: number;
  heroWins: number;
  splits: number;
  botNetChips: number;
  showdownsReached: number;
  botShowdownWins: number;
  botFoldWins: number;
  equityCurve: HandEquityPoint[];
  streetStats: Record<"preflop" | "flop" | "turn" | "river", StreetAggregate>;
}

export interface BotDecisionAnalysis {
  id: string;
  handNumber: number;
  street: Street;
  timestamp: number;
  pot: number;
  toCall: number;
  spr: number;
  potOdds: number;
  botStack: number;
  heroStack: number;
  botBet: number;
  heroBet: number;
  dealer: PlayerId;
  board: Card[];
  botCards: Card[];
  heroCards?: Card[];
  solverMode: "blueprint" | "river-subgame";
  modeLabel: string;
  modeDetail: string;
  nodeId: number;
  bucketId: number | null;
  bucketTotal: number | null;
  handClass: string;
  handCategory: string;
  boardTexture: string;
  equityVsRange: number; // 0..100
  equityVsRandom: number; // 0..100
  effectiveCombos: number;
  totalUnblocked: number;
  rangePct: number; // 0..100
  offTreeTranslation: OffTreeTranslation;
  runoutHistogram: number[] | null; // 30 bins on flop/turn
  ochsProfile: number[] | null; // 8 clusters on river
  peerHands: string[];
  botStrategyMatrix: number[][][]; // 13 x 13 x 5 [fold, passive, betSmall, betBig, allin]
  oppRangeMatrix: number[][]; // 13 x 13 reach 0..1
  policyConviction: number; // 0..100 = (1 - H/Hmax) * 100
  policyEntropy: number; // Shannon entropy in bits
  spotType: "Pure Decision" | "Equilibrium Mix" | "Polarized Bluff Mix";
  evGapBb: number;
  rngRoll: number; // 0..1
  winPct: number; // 0..100 for chosen action
  purifyThreshold: number;
  actionHistory: HistoryStep[];
  chosenActionId: string;
  chosenAction: ActionType;
  chosenAmount: number;
  probabilities: ActionProbability[];
  riverSubgame?: RiverSubgameInfo;
  handTimeline: TimelineStep[];
  summary: string;
  source: "local-api" | "demo-engine";
}

export interface GameState {
  handNumber: number;
  street: Street;
  pot: number;
  heroStack: number;
  botStack: number;
  botStartStack: number;
  heroBet: number;
  botBet: number;
  dealer: PlayerId;
  activePlayer: PlayerId | null;
  heroCards: Card[];
  botCards: Card[];
  communityCards: Card[];
  deck: Card[];
  actions: HandAction[];
  winner: PlayerId | "split" | null;
  winningReason: string | null;
  minRaiseTo: number;
  lastRaiseIncrement: number;
}

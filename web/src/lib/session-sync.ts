import { BotDecisionAnalysis, GameState, SessionStats } from "./poker-types";
import { EMPTY_SESSION_STATS } from "./poker-engine";

export const SCHEMA_VERSION = 4;

export interface SyncedSessionPayload {
  schemaVersion: number;
  game: GameState;
  analyses: BotDecisionAnalysis[];
  stats: SessionStats;
  updatedAt: number;
  senderId: string;
}

const LEGACY_KEYS = [
  "poker_agent_session_v1",
  "poker_agent_session_v2",
  "poker_agent_session_v3",
];
const STORAGE_KEY = "poker_agent_session_v4";
const CHANNEL_NAME = "poker_agent_session_v4";

export function isValidSessionPayload(raw: unknown): raw is SyncedSessionPayload {
  if (!raw || typeof raw !== "object") return false;
  const p = raw as Partial<SyncedSessionPayload>;
  if (p.schemaVersion !== SCHEMA_VERSION) return false;
  if (!p.game || typeof p.game !== "object") return false;
  if (typeof p.game.botStartStack !== "number") return false;
  if (!p.stats || !Array.isArray(p.stats.equityCurve) || !p.stats.streetStats) return false;
  if (!Array.isArray(p.analyses)) return false;

  for (const item of p.analyses) {
    if (!item || typeof item !== "object") return false;
    const a = item as Partial<BotDecisionAnalysis>;
    if (typeof a.nodeId !== "number" || typeof a.policyConviction !== "number") return false;
    if (!Array.isArray(a.actionHistory) || !Array.isArray(a.handTimeline)) return false;
    if (!Array.isArray(a.botStrategyMatrix) || !Array.isArray(a.oppRangeMatrix)) return false;
  }

  return true;
}

export function loadSession(): SyncedSessionPayload | null {
  if (typeof window === "undefined") return null;
  try {
    for (const k of LEGACY_KEYS) {
      window.localStorage.removeItem(k);
    }
    const raw = window.localStorage.getItem(STORAGE_KEY);
    if (!raw) return null;
    const parsed: unknown = JSON.parse(raw);
    if (!isValidSessionPayload(parsed)) {
      window.localStorage.removeItem(STORAGE_KEY);
      return null;
    }
    return {
      ...parsed,
      stats: parsed.stats ?? EMPTY_SESSION_STATS,
    };
  } catch {
    return null;
  }
}

export function saveAndBroadcastSession(
  game: GameState,
  analyses: BotDecisionAnalysis[],
  stats: SessionStats,
  senderId: string
): void {
  if (typeof window === "undefined") return;
  const payload: SyncedSessionPayload = {
    schemaVersion: SCHEMA_VERSION,
    game,
    analyses: analyses.slice(0, 80),
    stats,
    updatedAt: Date.now(),
    senderId,
  };
  try {
    window.localStorage.setItem(STORAGE_KEY, JSON.stringify(payload));
  } catch {
    // Ignore storage quota errors
  }

  if (typeof BroadcastChannel !== "undefined") {
    try {
      const ch = new BroadcastChannel(CHANNEL_NAME);
      ch.postMessage(payload);
      ch.close();
    } catch {
      // Ignore broadcast errors
    }
  }
}

export function subscribeSession(
  selfId: string,
  onUpdate: (payload: SyncedSessionPayload) => void
): () => void {
  if (typeof window === "undefined") return () => {};

  let ch: BroadcastChannel | null = null;
  if (typeof BroadcastChannel !== "undefined") {
    try {
      ch = new BroadcastChannel(CHANNEL_NAME);
      ch.onmessage = (ev: MessageEvent<unknown>) => {
        if (isValidSessionPayload(ev.data) && ev.data.senderId !== selfId) {
          onUpdate({
            ...ev.data,
            stats: ev.data.stats ?? EMPTY_SESSION_STATS,
          });
        }
      };
    } catch {
      ch = null;
    }
  }

  const onStorage = (ev: StorageEvent) => {
    if (ev.key !== STORAGE_KEY || !ev.newValue) return;
    try {
      const parsed: unknown = JSON.parse(ev.newValue);
      if (isValidSessionPayload(parsed) && parsed.senderId !== selfId) {
        onUpdate({
          ...parsed,
          stats: parsed.stats ?? EMPTY_SESSION_STATS,
        });
      }
    } catch {
      // Ignore parse errors
    }
  };

  window.addEventListener("storage", onStorage);

  return () => {
    window.removeEventListener("storage", onStorage);
    if (ch) {
      ch.close();
    }
  };
}

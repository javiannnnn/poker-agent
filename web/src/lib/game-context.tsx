"use client";

import React, {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useRef,
  useState,
} from "react";
import {
  ActionType,
  BotDecisionAnalysis,
  GameState,
  SessionStats,
} from "./poker-types";
import {
  applyAction,
  buildActionString,
  computeBotDecision,
  EMPTY_SESSION_STATS,
  recordCompletedHand,
  recordDecisionStats,
  STARTING_STACK,
  startNewHand,
} from "./poker-engine";
import {
  loadSession,
  saveAndBroadcastSession,
  subscribeSession,
} from "./session-sync";

interface SessionState {
  game: GameState;
  analyses: BotDecisionAnalysis[];
  stats: SessionStats;
}

interface GameContextValue {
  hydrated: boolean;
  game: GameState;
  analyses: BotDecisionAnalysis[];
  stats: SessionStats;
  selectedAnalysisId: string | null;
  setSelectedAnalysisId: (id: string | null) => void;
  botThinking: boolean;
  backendStatus: "demo" | "connected" | "error";
  logOpen: boolean;
  setLogOpen: React.Dispatch<React.SetStateAction<boolean>>;
  heroAct: (type: ActionType, amount?: number) => void;
  dealNextHand: () => void;
  resetSession: () => void;
}

const INITIAL_SSR_GAME: GameState = {
  handNumber: 1,
  street: "preflop",
  pot: 150,
  heroStack: STARTING_STACK - 50,
  botStack: STARTING_STACK - 100,
  botStartStack: STARTING_STACK,
  heroBet: 50,
  botBet: 100,
  dealer: "hero",
  activePlayer: "hero",
  heroCards: [],
  botCards: [],
  communityCards: [],
  deck: [],
  actions: [],
  winner: null,
  winningReason: null,
  minRaiseTo: 200,
  lastRaiseIncrement: 100,
};

const API_BASE = process.env.NEXT_PUBLIC_POKER_API_URL?.replace(/\/$/, "") ?? "";

const GameContext = createContext<GameContextValue | null>(null);

export function GameProvider({ children }: { children: React.ReactNode }) {
  const [hydrated, setHydrated] = useState(false);
  const [session, setSession] = useState<SessionState>({
    game: INITIAL_SSR_GAME,
    analyses: [],
    stats: EMPTY_SESSION_STATS,
  });
  const [selectedAnalysisId, setSelectedAnalysisId] = useState<string | null>(null);
  const [backendStatus, setBackendStatus] = useState<"demo" | "connected" | "error">("demo");
  const [logOpen, setLogOpen] = useState(false);

  const tabIdRef = useRef<string>("tab-init");

  useEffect(() => {
    const id =
      typeof crypto !== "undefined" && crypto.randomUUID
        ? crypto.randomUUID()
        : `tab-${Date.now()}`;
    tabIdRef.current = id;

    const timer = setTimeout(() => {
      const saved = loadSession();
      if (saved) {
        setSession({
          game: saved.game,
          analyses: saved.analyses,
          stats: saved.stats,
        });
        if (saved.analyses[0]) {
          setSelectedAnalysisId(saved.analyses[0].id);
        }
      } else {
        const fresh = startNewHand();
        setSession({
          game: fresh,
          analyses: [],
          stats: EMPTY_SESSION_STATS,
        });
        saveAndBroadcastSession(fresh, [], EMPTY_SESSION_STATS, id);
      }
      setHydrated(true);
    }, 0);

    if (API_BASE) {
      fetch(`${API_BASE}/api/health`)
        .then((r) => setBackendStatus(r.ok ? "connected" : "error"))
        .catch(() => setBackendStatus("demo"));
    }

    const unsubscribe = subscribeSession(id, (payload) => {
      setSession({
        game: payload.game,
        analyses: payload.analyses,
        stats: payload.stats,
      });
    });

    return () => {
      clearTimeout(timer);
      unsubscribe();
    };
  }, []);

  const heroAct = useCallback((type: ActionType, amount?: number) => {
    setSession((prev) => {
      const nextGame = applyAction(prev.game, "hero", type, amount);
      const nextStats = recordCompletedHand(prev.stats, prev.game, nextGame);
      saveAndBroadcastSession(nextGame, prev.analyses, nextStats, tabIdRef.current);
      return {
        ...prev,
        game: nextGame,
        stats: nextStats,
      };
    });
  }, []);

  const dealNextHand = useCallback(() => {
    setSession((prev) => {
      const nextGame = startNewHand(prev.game);
      saveAndBroadcastSession(nextGame, prev.analyses, prev.stats, tabIdRef.current);
      return {
        ...prev,
        game: nextGame,
      };
    });
  }, []);

  const resetSession = useCallback(() => {
    const fresh = startNewHand();
    setSession({
      game: fresh,
      analyses: [],
      stats: EMPTY_SESSION_STATS,
    });
    setSelectedAnalysisId(null);
    saveAndBroadcastSession(fresh, [], EMPTY_SESSION_STATS, tabIdRef.current);
  }, []);

  const botThinking =
    hydrated && session.game.activePlayer === "bot" && session.game.winner === null;

  useEffect(() => {
    if (!hydrated || session.game.activePlayer !== "bot" || session.game.winner !== null) {
      return;
    }
    // /analysis is strictly a read-only live mirror
    if (typeof window !== "undefined" && window.location.pathname === "/analysis") {
      return;
    }

    let cancelled = false;
    const currentGame = session.game;

    const runDecision = async () => {
      let decision: {
        action: ActionType;
        amount?: number;
        analysis: BotDecisionAnalysis;
      } | null = null;

      if (API_BASE && backendStatus === "connected") {
        try {
          const ctrl = new AbortController();
          const t = setTimeout(() => ctrl.abort(), 4000);
          const res = await fetch(`${API_BASE}/api/decide`, {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            signal: ctrl.signal,
            body: JSON.stringify({
              handNumber: currentGame.handNumber,
              actionString: buildActionString(currentGame),
              botCards: currentGame.botCards.map((c) => `${c.rank}${c.suit}`),
              heroCards: currentGame.heroCards.map((c) => `${c.rank}${c.suit}`),
              board: currentGame.communityCards.map((c) => `${c.rank}${c.suit}`),
              pot: currentGame.pot,
              botStack: currentGame.botStack,
              heroStack: currentGame.heroStack,
              botBet: currentGame.botBet,
              heroBet: currentGame.heroBet,
              dealer: currentGame.dealer,
            }),
          });
          clearTimeout(t);
          if (res.ok) {
            decision = await res.json();
          }
        } catch {
          // Fall back to local simulation
        }
      }

      if (cancelled) return;
      if (!decision) {
        decision = computeBotDecision(currentGame);
      }

      setSession((prev) => {
        if (
          prev.game.handNumber !== currentGame.handNumber ||
          prev.game.actions.length !== currentGame.actions.length ||
          prev.game.activePlayer !== "bot" ||
          prev.game.winner !== null
        ) {
          return prev;
        }
        const nextAnalyses = [decision!.analysis, ...prev.analyses].slice(0, 80);
        const nextGame = applyAction(
          prev.game,
          "bot",
          decision!.action,
          decision!.amount
        );
        const withDecisionStat = recordDecisionStats(
          prev.stats,
          prev.game.street,
          decision!.action
        );
        const nextStats = recordCompletedHand(withDecisionStat, prev.game, nextGame);
        setSelectedAnalysisId(decision!.analysis.id);
        saveAndBroadcastSession(nextGame, nextAnalyses, nextStats, tabIdRef.current);
        return {
          game: nextGame,
          analyses: nextAnalyses,
          stats: nextStats,
        };
      });
    };

    const timer = setTimeout(runDecision, 380);

    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, [hydrated, session.game, backendStatus]);

  return (
    <GameContext.Provider
      value={{
        hydrated,
        game: session.game,
        analyses: session.analyses,
        stats: session.stats,
        selectedAnalysisId,
        setSelectedAnalysisId,
        botThinking,
        backendStatus,
        logOpen,
        setLogOpen,
        heroAct,
        dealNextHand,
        resetSession,
      }}
    >
      {children}
    </GameContext.Provider>
  );
}

export function useGame() {
  const ctx = useContext(GameContext);
  if (!ctx) throw new Error("useGame must be used within GameProvider");
  return ctx;
}

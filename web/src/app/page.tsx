"use client";

import Link from "next/link";
import { useCallback, useEffect, useMemo, useState } from "react";
import { useGame } from "@/lib/game-context";
import { PlayingCard } from "@/components/PlayingCard";
import { BIG_BLIND } from "@/lib/poker-engine";
import { Street } from "@/lib/poker-types";

const STREETS: Street[] = ["preflop", "flop", "turn", "river"];

export default function PlayPage() {
  const {
    hydrated,
    game,
    botThinking,
    backendStatus,
    logOpen,
    setLogOpen,
    heroAct,
    dealNextHand,
    resetSession,
  } = useGame();

  const isHeroTurn =
    hydrated && game.activePlayer === "hero" && game.winner === null;
  const toCall = Math.max(0, game.botBet - game.heroBet);
  const maxHeroTotal = game.heroBet + game.heroStack;
  const minRaiseTotal = Math.min(
    maxHeroTotal,
    Math.max(game.minRaiseTo, game.botBet + BIG_BLIND)
  );

  const betContextKey = `${game.handNumber}-${game.street}-${minRaiseTotal}`;
  const [betDraft, setBetDraft] = useState<{ key: string; value: number }>({
    key: betContextKey,
    value: minRaiseTotal,
  });
  const betTarget =
    betDraft.key === betContextKey ? betDraft.value : minRaiseTotal;
  const setBetTarget = useCallback(
    (val: number) => setBetDraft({ key: betContextKey, value: val }),
    [betContextKey]
  );

  const thirdPotTotal = useMemo(
    () =>
      Math.min(
        maxHeroTotal,
        Math.max(
          minRaiseTotal,
          game.heroBet + toCall + Math.round(game.pot * 0.33)
        )
      ),
    [maxHeroTotal, minRaiseTotal, game.heroBet, toCall, game.pot]
  );

  const halfPotTotal = useMemo(
    () =>
      Math.min(
        maxHeroTotal,
        Math.max(
          minRaiseTotal,
          game.heroBet + toCall + Math.round(game.pot * 0.5)
        )
      ),
    [maxHeroTotal, minRaiseTotal, game.heroBet, toCall, game.pot]
  );

  const fullPotTotal = useMemo(
    () =>
      Math.min(
        maxHeroTotal,
        Math.max(minRaiseTotal, game.heroBet + toCall + game.pot)
      ),
    [maxHeroTotal, minRaiseTotal, game.heroBet, toCall, game.pot]
  );

  const handlePrimaryBet = useCallback(() => {
    if (!isHeroTurn || game.heroStack <= toCall) return;
    heroAct(game.botBet === 0 ? "bet" : "raise", betTarget);
  }, [isHeroTurn, game.heroStack, game.botBet, toCall, heroAct, betTarget]);

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const tag = (e.target as HTMLElement | null)?.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA") return;

      if (game.winner !== null) {
        if (e.code === "Space" || e.key === "Enter") {
          e.preventDefault();
          dealNextHand();
        }
        return;
      }

      if (!isHeroTurn) return;

      const key = e.key.toLowerCase();
      if (key === "f") {
        e.preventDefault();
        heroAct("fold");
      } else if (key === "c") {
        e.preventDefault();
        heroAct(toCall === 0 ? "check" : "call");
      } else if (key === "r") {
        e.preventDefault();
        handlePrimaryBet();
      }
    };

    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [game.winner, isHeroTurn, toCall, heroAct, dealNextHand, handlePrimaryBet]);

  const revealBotCards = game.street === "showdown";
  const lastBotAction = [...game.actions]
    .reverse()
    .find((a) => a.actor === "bot");

  return (
    <div className="min-h-screen bg-[#07080A] text-[#F2F4F7] flex flex-col">
      <div className="max-w-[1440px] w-full mx-auto px-5 pb-5 flex-1 flex flex-col gap-3.5">
        {/* Top Bar (matches /analysis navigation bar) */}
        <header className="flex flex-wrap items-center justify-between gap-3 border-b border-white/[0.08] min-h-[44px]">
          <div className="flex items-center gap-5">
            <span className="num text-xs font-semibold text-[#F2F4F7]/75">
              Hand #{game.handNumber} · 50 / 100
            </span>

            <div className="hidden sm:flex items-stretch gap-3">
              {STREETS.map((st) => {
                const active = game.street === st;
                return (
                  <span
                    key={st}
                    className={`py-2.5 text-[11px] font-semibold uppercase tracking-[0.06em] border-b-2 transition-colors ${
                      active
                        ? "text-[#F2F4F7] border-[#F5C400]"
                        : "text-[#F2F4F7]/40 border-transparent"
                    }`}
                  >
                    {st}
                  </span>
                );
              })}
            </div>
          </div>

          <div className="flex items-center gap-2 py-1.5">
            <span className="num text-[10.5px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/45 mr-1">
              {backendStatus === "connected" ? "Live Engine" : "Demo Sim"}
            </span>

            <button
              type="button"
              onClick={() => setLogOpen((v) => !v)}
              className="px-2.5 py-1 rounded-[3px] text-[11px] font-semibold border border-white/[0.08] text-[#F2F4F7]/70 hover:text-[#F2F4F7] hover:border-white/25 transition-colors cursor-pointer num"
            >
              Log ({game.actions.length})
            </button>

            <button
              type="button"
              onClick={resetSession}
              className="px-2.5 py-1 rounded-[3px] text-[11px] font-semibold border border-white/[0.08] text-[#F2F4F7]/70 hover:text-[#F2F4F7] hover:border-white/25 transition-colors cursor-pointer"
            >
              Reset
            </button>

            <Link
              href="/analysis"
              target="_blank"
              className="px-2.5 py-1 rounded-[3px] text-[11px] font-semibold border border-[#F5C400]/50 text-[#F5C400] hover:bg-[#F5C400]/10 transition-colors"
            >
              Analysis ↗
            </Link>
          </div>
        </header>

        {/* Architectural Table Stage */}
        <section
          aria-label="Heads-Up Poker Table"
          className="relative flex-1 min-h-[500px] sm:min-h-[540px] rounded-[6px] border border-white/[0.08] bg-[radial-gradient(ellipse_at_50%_45%,_#111F1B_0%,_#0A1110_70%,_#07080A_100%)] px-6 sm:px-12 py-6 flex flex-col justify-between gap-4"
        >
          {/* Bot Seat */}
          <div className="flex flex-col items-center gap-2">
            <div className="flex items-center gap-4">
              <div className="flex gap-1.5">
                <PlayingCard
                  card={game.botCards[0]}
                  faceDown={!revealBotCards}
                  size="md"
                  delayMs={40}
                />
                <PlayingCard
                  card={game.botCards[1]}
                  faceDown={!revealBotCards}
                  size="md"
                  delayMs={100}
                />
              </div>

              <div
                className={`pl-3 border-l-2 transition-colors ${
                  botThinking ? "border-[#F5C400]" : "border-white/[0.12]"
                }`}
              >
                <div className="flex items-center gap-2">
                  <span className="font-display text-sm font-bold text-[#F2F4F7]">
                    Poker Bot
                  </span>
                  {game.dealer === "bot" && (
                    <span className="text-[10px] font-bold uppercase tracking-[0.08em] text-[#F5C400]">
                      BTN
                    </span>
                  )}
                  {botThinking && (
                    <span className="text-[10.5px] font-bold uppercase tracking-[0.06em] text-[#F5C400] animate-pulse">
                      Thinking…
                    </span>
                  )}
                </div>
                <div className="num text-xs text-[#F2F4F7]/65 mt-0.5">
                  {game.botStack.toLocaleString()} chips ·{" "}
                  {(game.botStack / BIG_BLIND).toFixed(1)} BB
                </div>
                <div className="num text-[11px] text-[#F2F4F7]/45 mt-0.5 flex items-center gap-2">
                  {game.botBet > 0 && (
                    <span className="text-[#F5C400] font-semibold">
                      Bet {game.botBet.toLocaleString()}
                    </span>
                  )}
                  {lastBotAction && !botThinking && (
                    <span className="uppercase tracking-wide">
                      Last: {lastBotAction.type}
                      {lastBotAction.amount > 0
                        ? ` ${lastBotAction.amount.toLocaleString()}`
                        : ""}
                    </span>
                  )}
                </div>
              </div>
            </div>
          </div>

          {/* Center Pot & Board */}
          <div className="my-2 flex flex-col items-center gap-4">
            <div className="font-display num flex items-baseline gap-2.5">
              <span className="text-[11px] uppercase tracking-[0.08em] text-[#F2F4F7]/45 font-semibold">
                Pot
              </span>
              <span className="text-xl sm:text-2xl font-bold text-[#F2F4F7]">
                {game.pot.toLocaleString()}
              </span>
              <span className="text-sm font-semibold text-[#F5C400]">
                ({(game.pot / BIG_BLIND).toFixed(1)} BB)
              </span>
            </div>

            <div className="flex items-center justify-center gap-2 sm:gap-3.5">
              {[0, 1, 2, 3, 4].map((idx) => (
                <PlayingCard
                  key={`${game.handNumber}-board-${idx}-${
                    game.communityCards[idx]?.rank ?? "empty"
                  }`}
                  card={game.communityCards[idx]}
                  size="xl"
                  delayMs={idx * 65}
                />
              ))}
            </div>

            {game.winner && (
              <div className="animate-panel-enter px-4 py-2 rounded-[3px] bg-[#0C0E12] border border-[#F5C400]">
                <p className="font-display text-sm font-semibold text-[#F2F4F7]">
                  {game.winningReason}
                </p>
              </div>
            )}
          </div>

          {/* Hero Seat */}
          <div className="flex flex-col items-center gap-2">
            <div className="flex items-center gap-4">
              <div className="flex gap-1.5">
                <PlayingCard
                  card={game.heroCards[0]}
                  size="lg"
                  delayMs={60}
                  className="hover:-translate-y-1"
                />
                <PlayingCard
                  card={game.heroCards[1]}
                  size="lg"
                  delayMs={120}
                  className="hover:-translate-y-1"
                />
              </div>

              <div
                className={`pl-3 border-l-2 transition-colors ${
                  isHeroTurn ? "border-[#F5C400]" : "border-white/[0.12]"
                }`}
              >
                <div className="flex items-center gap-2">
                  <span className="font-display text-sm font-bold text-[#F2F4F7]">
                    You
                  </span>
                  {game.dealer === "hero" && (
                    <span className="text-[10px] font-bold uppercase tracking-[0.08em] text-[#F5C400]">
                      BTN
                    </span>
                  )}
                  {isHeroTurn && (
                    <span className="text-[10px] font-bold uppercase tracking-[0.08em] text-[#F5C400]">
                      Your Turn
                    </span>
                  )}
                </div>
                <div className="num text-xs text-[#F2F4F7]/65 mt-0.5">
                  {game.heroStack.toLocaleString()} chips ·{" "}
                  {(game.heroStack / BIG_BLIND).toFixed(1)} BB
                </div>
                {game.heroBet > 0 && (
                  <div className="num text-[11px] font-semibold text-[#F5C400] mt-0.5">
                    Bet {game.heroBet.toLocaleString()}
                  </div>
                )}
              </div>
            </div>
          </div>
        </section>

        {/* Action Dock */}
        <section
          aria-label="Player Actions"
          className="max-w-3xl w-full mx-auto rounded-[4px] bg-[#0C0E12] border border-white/[0.08] p-3.5 flex flex-col gap-3"
        >
          {game.winner ? (
            <div className="flex flex-wrap items-center justify-between gap-3">
              <p className="text-xs text-[#F2F4F7]/65">
                Hand #{game.handNumber} complete. Press{" "}
                <kbd className="px-1.5 py-0.5 rounded-[2px] bg-[#14171D] border border-white/[0.12] text-[11px] font-semibold text-[#F2F4F7]">
                  Space
                </kbd>{" "}
                for next hand.
              </p>
              <button
                type="button"
                onClick={dealNextHand}
                className="px-5 py-2 rounded-[3px] text-xs font-bold uppercase tracking-[0.04em] bg-[#F5C400] text-[#07080A] hover:bg-[#ffd11a] active:scale-[0.98] transition-all cursor-pointer"
              >
                Deal Next Hand
              </button>
            </div>
          ) : (
            <>
              <div className="grid grid-cols-3 gap-2.5">
                <button
                  type="button"
                  disabled={!isHeroTurn}
                  onClick={() => heroAct("fold")}
                  className="py-2.5 px-4 rounded-[3px] text-xs font-semibold bg-[#14171D] text-[#F2F4F7]/80 hover:text-[#F2F4F7] hover:border-white/25 border border-white/[0.08] active:scale-[0.98] disabled:opacity-35 disabled:pointer-events-none transition-all cursor-pointer flex items-center justify-center gap-2"
                >
                  <span>Fold</span>
                  <kbd className="hidden sm:inline text-[10px] px-1.5 py-0.5 rounded-[2px] bg-[#07080A] text-[#F2F4F7]/50">
                    F
                  </kbd>
                </button>

                {toCall === 0 ? (
                  <button
                    type="button"
                    disabled={!isHeroTurn}
                    onClick={() => heroAct("check")}
                    className="py-2.5 px-4 rounded-[3px] text-xs font-semibold bg-[#2E3846] text-[#F2F4F7] hover:bg-[#384456] border border-white/[0.12] active:scale-[0.98] disabled:opacity-35 disabled:pointer-events-none transition-all cursor-pointer flex items-center justify-center gap-2"
                  >
                    <span>Check</span>
                    <kbd className="hidden sm:inline text-[10px] px-1.5 py-0.5 rounded-[2px] bg-[#14171D] text-[#F2F4F7]/65">
                      C
                    </kbd>
                  </button>
                ) : (
                  <button
                    type="button"
                    disabled={!isHeroTurn}
                    onClick={() => heroAct("call")}
                    className="py-2.5 px-4 rounded-[3px] text-xs font-semibold bg-[#2E3846] text-[#F2F4F7] hover:bg-[#384456] border border-white/[0.14] active:scale-[0.98] disabled:opacity-35 disabled:pointer-events-none transition-all num cursor-pointer flex items-center justify-center gap-2"
                  >
                    <span>
                      Call {Math.min(toCall, game.heroStack).toLocaleString()}
                    </span>
                    <kbd className="hidden sm:inline text-[10px] px-1.5 py-0.5 rounded-[2px] bg-[#14171D] text-[#F2F4F7]/65">
                      C
                    </kbd>
                  </button>
                )}

                {game.heroStack > toCall ? (
                  <button
                    type="button"
                    disabled={!isHeroTurn}
                    onClick={handlePrimaryBet}
                    className="py-2.5 px-4 rounded-[3px] text-xs font-bold bg-[#F5C400] text-[#07080A] hover:bg-[#ffd11a] active:scale-[0.98] disabled:opacity-35 disabled:pointer-events-none transition-all num cursor-pointer flex items-center justify-center gap-2"
                  >
                    <span>
                      {game.botBet === 0 ? "Bet" : "Raise"}{" "}
                      {betTarget.toLocaleString()}
                    </span>
                    <kbd className="hidden sm:inline text-[10px] px-1.5 py-0.5 rounded-[2px] bg-[#07080A]/15 text-[#07080A]">
                      R
                    </kbd>
                  </button>
                ) : (
                  <div className="py-2.5 px-4 rounded-[3px] text-xs font-medium text-[#F2F4F7]/40 bg-[#14171D] border border-white/[0.08] flex items-center justify-center">
                    All-In Cap
                  </div>
                )}
              </div>

              {game.heroStack > toCall && (
                <div className="flex flex-wrap items-center gap-3 pt-0.5">
                  <div className="flex items-center gap-1.5">
                    {[
                      { label: "Min", val: minRaiseTotal },
                      { label: "1/3", val: thirdPotTotal },
                      { label: "1/2", val: halfPotTotal },
                      { label: "Pot", val: fullPotTotal },
                      { label: "All-In", val: maxHeroTotal },
                    ].map((preset) => (
                      <button
                        key={preset.label}
                        type="button"
                        disabled={!isHeroTurn}
                        onClick={() => setBetTarget(preset.val)}
                        className={`px-2.5 py-1 rounded-[3px] text-[11px] font-semibold num border transition-colors cursor-pointer disabled:opacity-35 ${
                          betTarget === preset.val
                            ? "bg-[#F5C400]/12 text-[#F5C400] border-[#F5C400]"
                            : "bg-[#14171D] text-[#F2F4F7]/65 hover:text-[#F2F4F7] border-white/[0.08]"
                        }`}
                      >
                        {preset.label}
                      </button>
                    ))}
                  </div>

                  <input
                    type="range"
                    aria-label="Bet size"
                    min={minRaiseTotal}
                    max={maxHeroTotal}
                    step={10}
                    value={betTarget}
                    disabled={!isHeroTurn}
                    onChange={(e) => setBetTarget(Number(e.target.value))}
                    className="poker-slider flex-1 min-w-[140px]"
                  />

                  <span className="text-xs font-semibold text-[#F2F4F7]/70 num w-16 text-right">
                    {(betTarget / BIG_BLIND).toFixed(1)} BB
                  </span>
                </div>
              )}
            </>
          )}
        </section>
      </div>

      {/* Slide-over Hand Log Drawer */}
      <div
        className={`fixed inset-0 z-40 transition-opacity duration-200 ${
          logOpen
            ? "opacity-100 pointer-events-auto"
            : "opacity-0 pointer-events-none"
        }`}
      >
        <div
          className="absolute inset-0 bg-black/60 backdrop-blur-xs"
          onClick={() => setLogOpen(false)}
          aria-hidden="true"
        />
        <aside
          aria-label="Hand Action Log"
          className={`absolute right-0 top-0 bottom-0 w-full max-w-xs bg-[#0A0B0E] border-l border-white/[0.08] p-5 flex flex-col transition-transform duration-250 ease-out ${
            logOpen ? "translate-x-0" : "translate-x-full"
          }`}
        >
          <div className="flex items-center justify-between pb-3 border-b border-white/[0.08]">
            <h2 className="font-display text-sm font-bold text-[#F2F4F7]">
              Hand #{game.handNumber} Log
            </h2>
            <button
              type="button"
              onClick={() => setLogOpen(false)}
              className="text-xs text-[#F2F4F7]/65 hover:text-[#F2F4F7] px-2 py-1 rounded-[3px] border border-white/[0.08] cursor-pointer"
            >
              Close
            </button>
          </div>

          <div className="flex-1 overflow-y-auto py-2">
            {game.actions.length === 0 ? (
              <p className="text-xs text-[#F2F4F7]/45 py-3">
                No actions yet in Hand #{game.handNumber}.
              </p>
            ) : (
              game.actions.map((act) => (
                <div
                  key={act.id}
                  className="flex items-center justify-between text-xs py-2 border-b border-white/[0.06]"
                >
                  <span className="text-[#F2F4F7]/45 uppercase text-[10px] font-semibold tracking-[0.06em]">
                    {act.street}
                  </span>
                  <span className="font-semibold text-[#F2F4F7] num">
                    {act.actor === "hero" ? "You" : "Bot"} {act.type}
                    {act.amount > 0 ? ` ${act.amount.toLocaleString()}` : ""}
                  </span>
                </div>
              ))
            )}
          </div>
        </aside>
      </div>
    </div>
  );
}

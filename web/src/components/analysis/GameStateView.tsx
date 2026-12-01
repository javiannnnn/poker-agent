"use client";

import { PlayingCard } from "@/components/PlayingCard";
import { BIG_BLIND } from "@/lib/poker-engine";
import { BotDecisionAnalysis, GameState } from "@/lib/poker-types";
import { RangeMatrix13x13 } from "./RangeMatrix13x13";

interface GameStateViewProps {
  game: GameState;
  analysis: BotDecisionAnalysis;
  revealHero: boolean;
}

export function GameStateView({
  game,
  analysis,
  revealHero,
}: GameStateViewProps) {
  const isBotTurn = game.activePlayer === "bot" && game.winner === null;

  return (
    <div className="grid grid-cols-1 lg:grid-cols-2 gap-6 items-start">
      <div className="flex flex-col gap-4">
        <section
          aria-label="Expanded read-only live poker table"
          className="border border-white/[0.08] rounded-[6px] p-5 flex flex-col justify-between gap-4 bg-[radial-gradient(ellipse_at_50%_45%,#111F1B_0%,#0A1110_70%,#07080A_100%)]"
        >
          <div className="flex items-center justify-between gap-3">
            <div className="flex items-center gap-3">
              <div className="flex gap-1">
                <PlayingCard card={analysis.botCards[0]} size="sm" />
                <PlayingCard card={analysis.botCards[1]} size="sm" />
              </div>
              <div>
                <div className="flex items-center gap-2">
                  <strong className="text-[13.5px]">Poker Bot (BB)</strong>
                  {isBotTurn && (
                    <span className="text-[10px] font-bold uppercase tracking-[0.08em] text-[#F5C400]">
                      To Act
                    </span>
                  )}
                </div>
                <div className="num text-xs text-[#F2F4F7]/60">
                  {analysis.botStack.toLocaleString()} (
                  {(analysis.botStack / BIG_BLIND).toFixed(1)} BB)
                </div>
              </div>
            </div>
            <span className="num text-xs text-[#F2F4F7]/60">
              SPR {analysis.spr.toFixed(1)}
            </span>
          </div>

          <div className="flex flex-col items-center gap-3">
            <div className="font-display num flex items-baseline gap-2">
              <span className="text-[11px] uppercase tracking-[0.06em] text-[#F2F4F7]/40">
                Pot
              </span>
              <strong className="text-lg">{analysis.pot.toLocaleString()}</strong>
              <span className="text-[13px] text-[#F5C400]">
                ({(analysis.pot / BIG_BLIND).toFixed(1)} BB)
              </span>
              <span className="text-[#F2F4F7]/40">
                · {analysis.street.toUpperCase()}
              </span>
            </div>
            <div className="flex gap-2 justify-center">
              {[0, 1, 2, 3, 4].map((i) => (
                <PlayingCard key={`gs-brd-${i}`} card={analysis.board[i]} size="sm" />
              ))}
            </div>
          </div>

          <div className="flex items-center justify-between gap-3">
            <div className="flex items-center gap-3">
              <div className="flex gap-1">
                <PlayingCard
                  card={analysis.heroCards?.[0] ?? game.heroCards[0]}
                  size="sm"
                  faceDown={!revealHero}
                />
                <PlayingCard
                  card={analysis.heroCards?.[1] ?? game.heroCards[1]}
                  size="sm"
                  faceDown={!revealHero}
                />
              </div>
              <div>
                <div className="flex items-center gap-2">
                  <strong className="text-[13.5px]">Hero (BTN)</strong>
                  {analysis.heroBet > 0 && (
                    <span className="num text-[11.5px] text-[#F5C400]">
                      Bet {analysis.heroBet}
                    </span>
                  )}
                </div>
                <div className="num text-xs text-[#F2F4F7]/60">
                  {analysis.heroStack.toLocaleString()} (
                  {(analysis.heroStack / BIG_BLIND).toFixed(1)} BB)
                </div>
              </div>
            </div>
            <span className="num text-xs text-[#F2F4F7]/60">
              {analysis.toCall > 0
                ? `To call ${analysis.toCall} (${(analysis.potOdds * 100).toFixed(1)}%)`
                : "First to act"}
            </span>
          </div>
        </section>

        <section className="pt-3 border-t border-white/[0.08] flex flex-col gap-2">
          <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
            Hand Progression &amp; Bayesian Range Narrowing
          </h2>
          <table className="w-full text-[11.5px] border-collapse">
            <thead>
              <tr className="border-b border-white/[0.08] text-[10px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/40">
                <th className="text-left py-1.5 px-1.5">Street</th>
                <th className="text-left py-1.5 px-1.5">Actor</th>
                <th className="text-left py-1.5 px-1.5">Action</th>
                <th className="text-left py-1.5 px-1.5">Pot</th>
                <th className="text-left py-1.5 px-1.5">Surviving Combos</th>
                <th className="text-left py-1.5 px-1.5">Bot Eq</th>
              </tr>
            </thead>
            <tbody>
              {analysis.handTimeline.map((step, idx) => {
                const pct = Math.min(
                  100,
                  Math.round(
                    (step.oppCombosAfter / Math.max(1, step.totalCombos)) * 100
                  )
                );
                return (
                  <tr
                    key={`${step.street}-${idx}`}
                    title={step.note}
                    className="border-b border-white/[0.04] num"
                  >
                    <td className="py-1.5 px-1.5 font-semibold">
                      {step.street}
                    </td>
                    <td className="py-1.5 px-1.5 text-[#F2F4F7]/60">
                      {step.actor}
                    </td>
                    <td className="py-1.5 px-1.5 font-bold text-[#F5C400]">
                      {step.token}
                    </td>
                    <td className="py-1.5 px-1.5">
                      {step.potAfter.toLocaleString()}
                    </td>
                    <td className="py-1.5 px-1.5">
                      <div className="flex items-center gap-2">
                        <div className="w-20 h-1.5 rounded-[2px] bg-white/[0.07] overflow-hidden">
                          <div
                            className="h-full bg-[#F5C400]"
                            style={{ width: `${pct}%` }}
                          />
                        </div>
                        <span>
                          {step.oppCombosAfter}/{step.totalCombos}
                        </span>
                      </div>
                    </td>
                    <td className="py-1.5 px-1.5">{step.equityAfter}%</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </section>
      </div>

      <div className="lg:border-l lg:border-white/[0.08] lg:pl-5 flex flex-col gap-4">
        <section className="flex flex-col gap-2">
          <div className="flex items-baseline justify-between gap-2">
            <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
              Engine Belief: Opponent Bayesian Range (13×13)
            </h2>
            <span className="num text-[11.5px] text-[#F2F4F7]/60">
              {analysis.effectiveCombos}/{analysis.totalUnblocked} combos (
              {analysis.rangePct}%)
            </span>
          </div>
          <RangeMatrix13x13 analysis={analysis} fixedMode="opp" />
        </section>

        <section className="pt-3 border-t border-white/[0.08] flex flex-col gap-2">
          <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
            Engine State Register
          </h2>
          <table className="w-full text-[11.5px] border-collapse">
            <tbody>
              <tr className="border-b border-white/[0.04]">
                <td className="py-1.5 text-[#F2F4F7]/45">Solver Mode</td>
                <td className="py-1.5 font-semibold">{analysis.modeLabel}</td>
              </tr>
              <tr className="border-b border-white/[0.04]">
                <td className="py-1.5 text-[#F2F4F7]/45">
                  Mapped Node / Bucket
                </td>
                <td className="py-1.5 num">
                  {analysis.bucketId !== null
                    ? `Node #${analysis.nodeId} · Bucket #${analysis.bucketId}/${analysis.bucketTotal}`
                    : "River Subgame Root (Exact 1,326 combos)"}
                </td>
              </tr>
              <tr className="border-b border-white/[0.04]">
                <td className="py-1.5 text-[#F2F4F7]/45">
                  Equity vs Range / Random
                </td>
                <td className="py-1.5 num">
                  {analysis.equityVsRange}% vs range · {analysis.equityVsRandom}
                  % vs random
                </td>
              </tr>
              <tr className="border-b border-white/[0.04]">
                <td className="py-1.5 text-[#F2F4F7]/45">Board Texture</td>
                <td className="py-1.5">{analysis.boardTexture}</td>
              </tr>
              <tr>
                <td className="py-1.5 text-[#F2F4F7]/45">Purify Threshold</td>
                <td className="py-1.5 num">
                  {(analysis.purifyThreshold * 100).toFixed(1)}% (actions below{" "}
                  {analysis.purifyThreshold} zeroed)
                </td>
              </tr>
            </tbody>
          </table>
        </section>
      </div>
    </div>
  );
}

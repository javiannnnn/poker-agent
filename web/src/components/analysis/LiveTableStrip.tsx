"use client";

import { PlayingCard } from "@/components/PlayingCard";
import { BIG_BLIND } from "@/lib/poker-engine";
import { BotDecisionAnalysis, GameState } from "@/lib/poker-types";

interface LiveTableStripProps {
  game: GameState;
  active: BotDecisionAnalysis | null;
  revealHero: boolean;
}

export function LiveTableStrip({ game, active, revealHero }: LiveTableStripProps) {
  const botCards = active?.botCards ?? game.botCards;
  const heroCards = active?.heroCards ?? game.heroCards;
  const board = active?.board ?? game.communityCards;
  const pot = active?.pot ?? game.pot;
  const street = (active?.street ?? game.street).toUpperCase();
  const handNumber = active?.handNumber ?? game.handNumber;
  const botStack = active?.botStack ?? game.botStack;
  const spr = active?.spr ?? (pot > 0 ? Number((botStack / pot).toFixed(1)) : 10);
  const heroBet = active?.heroBet ?? game.heroBet;
  const toCall = active?.toCall ?? Math.max(0, game.heroBet - game.botBet);
  const potOdds = active?.potOdds ?? (toCall > 0 ? toCall / (pot + toCall) : 0);
  const isBotTurn = game.activePlayer === "bot" && game.winner === null;

  return (
    <section
      aria-label="Live poker table mirror"
      className="border border-white/[0.08] rounded-[4px] px-4 py-2.5 flex flex-wrap items-center justify-between gap-4 bg-[linear-gradient(90deg,#0D1412_0%,#0B0D11_100%)]"
    >
      <div className="flex items-center gap-3">
        <div className="flex gap-1">
          <PlayingCard card={botCards[0]} size="xs" />
          <PlayingCard card={botCards[1]} size="xs" />
        </div>
        <div>
          <div className="flex items-center gap-2">
            <strong className="text-[13px] font-semibold text-[#F2F4F7]">
              Poker Bot (BB)
            </strong>
            {isBotTurn && (
              <span className="text-[10px] font-bold tracking-[0.08em] uppercase text-[#F5C400]">
                To Act
              </span>
            )}
          </div>
          <div className="num text-[11.5px] text-[#F2F4F7]/60">
            H#{handNumber} · {botStack.toLocaleString()} · SPR {spr.toFixed(1)}
          </div>
        </div>
      </div>

      <div className="flex items-center gap-3.5">
        <div className="font-display num flex items-baseline gap-2">
          <span className="text-[11px] uppercase tracking-[0.06em] text-[#F2F4F7]/40">
            Pot
          </span>
          <strong className="text-base text-[#F2F4F7]">
            {pot.toLocaleString()}
          </strong>
          <span className="text-xs text-[#F5C400]">
            ({(pot / BIG_BLIND).toFixed(1)} BB)
          </span>
          <span className="text-[#F2F4F7]/40">· {street}</span>
        </div>
        <div className="flex gap-1.5">
          {[0, 1, 2, 3, 4].map((i) => (
            <PlayingCard key={`strip-brd-${i}`} card={board[i]} size="xs" />
          ))}
        </div>
      </div>

      <div className="flex items-center gap-2.5">
        <div className="flex gap-1">
          <PlayingCard card={heroCards[0]} size="xs" faceDown={!revealHero} />
          <PlayingCard card={heroCards[1]} size="xs" faceDown={!revealHero} />
        </div>
        <div className="num text-[11.5px] text-[#F2F4F7]/60">
          <div className="font-bold text-[#F2F4F7]">
            Hero (BTN)
            {heroBet > 0 && (
              <span className="text-[#F5C400]"> · Bet {heroBet}</span>
            )}
          </div>
          <div>
            {toCall > 0
              ? `To call ${toCall} (${(potOdds * 100).toFixed(1)}%)`
              : "First to act"}
          </div>
        </div>
      </div>
    </section>
  );
}

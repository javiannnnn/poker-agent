"use client";

import { Card, Suit } from "@/lib/poker-types";

interface PlayingCardProps {
  card?: Card;
  faceDown?: boolean;
  size?: "xs" | "sm" | "md" | "lg" | "xl";
  delayMs?: number;
  className?: string;
}

const SUIT_COLOR: Record<Suit, string> = {
  s: "text-[#14181f]",
  c: "text-[#14181f]",
  h: "text-[#c02635]",
  d: "text-[#c02635]",
};

function SuitIcon({ suit, className }: { suit: Suit; className?: string }) {
  switch (suit) {
    case "s":
      return (
        <svg viewBox="0 0 24 24" fill="currentColor" className={className} aria-hidden="true">
          <path d="M12 2C9 6.5 4 9.5 4 14a4.5 4.5 0 0 0 7.2 3.6L10 21h4l-1.2-3.4A4.5 4.5 0 0 0 20 14c0-4.5-5-7.5-8-12z" />
        </svg>
      );
    case "h":
      return (
        <svg viewBox="0 0 24 24" fill="currentColor" className={className} aria-hidden="true">
          <path d="M12 21.35l-1.45-1.32C5.4 15.36 2 12.28 2 8.5 2 5.42 4.42 3 7.5 3c1.74 0 3.41.81 4.5 2.09C13.09 3.81 14.76 3 16.5 3 19.58 3 22 5.42 22 8.5c0 3.78-3.4 6.86-8.55 11.54L12 21.35z" />
        </svg>
      );
    case "d":
      return (
        <svg viewBox="0 0 24 24" fill="currentColor" className={className} aria-hidden="true">
          <path d="M12 2L4.5 12 12 22l7.5-10L12 2z" />
        </svg>
      );
    case "c":
      return (
        <svg viewBox="0 0 24 24" fill="currentColor" className={className} aria-hidden="true">
          <path d="M12 3a4 4 0 0 0-4 4c0 .7.2 1.3.5 1.9A4 4 0 0 0 4 13a4 4 0 0 0 6.2 3.3L9 21h6l-1.2-4.7A4 4 0 0 0 20 13a4 4 0 0 0-4.5-4.1c.3-.6.5-1.2.5-1.9a4 4 0 0 0-4-4z" />
        </svg>
      );
  }
}

const SIZE_CLASSES = {
  xs: {
    box: "w-[34px] h-[48px] rounded-[4px] p-1",
    rank: "text-[10.5px]",
    pipSm: "w-2 h-2",
    pipLg: "w-3.5 h-3.5",
  },
  sm: {
    box: "w-11 h-16 rounded-[4px] p-1.5",
    rank: "text-xs",
    pipSm: "w-2.5 h-2.5",
    pipLg: "w-5 h-5",
  },
  md: {
    box: "w-14 h-20 sm:w-16 sm:h-24 rounded-[6px] p-1.5",
    rank: "text-xs sm:text-sm",
    pipSm: "w-2.5 h-2.5 sm:w-3 sm:h-3",
    pipLg: "w-6 h-6 sm:w-7 sm:h-7",
  },
  lg: {
    box: "w-[68px] h-[98px] sm:w-[82px] sm:h-[118px] rounded-[6px] p-2",
    rank: "text-sm sm:text-base",
    pipSm: "w-3 h-3 sm:w-3.5 sm:h-3.5",
    pipLg: "w-7 h-7 sm:w-9 sm:h-9",
  },
  xl: {
    box: "w-[62px] h-[90px] sm:w-[86px] sm:h-[124px] lg:w-[104px] lg:h-[148px] rounded-[6px] p-2 sm:p-2.5",
    rank: "text-sm sm:text-lg lg:text-xl",
    pipSm: "w-3 h-3 sm:w-3.5 sm:h-3.5 lg:w-4 lg:h-4",
    pipLg: "w-7 h-7 sm:w-10 sm:h-10 lg:w-12 lg:h-12",
  },
};

export function PlayingCard({
  card,
  faceDown = false,
  size = "md",
  delayMs = 0,
  className = "",
}: PlayingCardProps) {
  const s = SIZE_CLASSES[size];

  if (!card && !faceDown) {
    return (
      <div
        className={`${s.box} border border-dashed border-[#2b423a]/70 bg-[#0b1713]/45 flex items-center justify-center transition-colors duration-300 ${className}`}
        aria-label="Empty card slot"
      >
        <div className="w-2 h-2 rounded-[2px] bg-[#243931]/60" />
      </div>
    );
  }

  if (faceDown || !card) {
    return (
      <div
        style={{ animationDelay: `${delayMs}ms` }}
        className={`${s.box} animate-card-deal bg-[#141d26] border border-[#2a3a4a] shadow-[0_10px_24px_rgba(0,0,0,0.5)] flex items-center justify-center transition-transform duration-300 ${className}`}
        aria-label="Face-down card"
      >
        <div className="w-full h-full rounded-[3px] border border-[#F5C400]/35 bg-[radial-gradient(circle_at_center,_#182028_0%,_#0D1217_100%)] flex items-center justify-center">
          <div className="w-4 h-4 sm:w-5 sm:h-5 rotate-45 border border-[#F5C400]/45" />
        </div>
      </div>
    );
  }

  const displayRank = card.rank === "T" ? "10" : card.rank;
  const colorClass = SUIT_COLOR[card.suit];

  return (
    <div
      style={{ animationDelay: `${delayMs}ms` }}
      className={`${s.box} animate-card-deal bg-[#f7f5f0] border border-[#dad3c5] shadow-[0_12px_28px_rgba(0,0,0,0.5)] flex flex-col justify-between select-none transition-transform duration-200 ${colorClass} ${className}`}
      aria-label={`${displayRank} of ${card.suit}`}
    >
      <div className="flex flex-col items-center leading-none self-start">
        <span className={`font-sans font-bold tracking-tight tabular-nums ${s.rank}`}>
          {displayRank}
        </span>
        <SuitIcon suit={card.suit} className={`${s.pipSm} mt-0.5`} />
      </div>

      <div className="self-center">
        <SuitIcon suit={card.suit} className={s.pipLg} />
      </div>

      {size !== "xs" && (
        <div className="flex flex-col items-center leading-none self-end rotate-180">
          <span className={`font-sans font-bold tracking-tight tabular-nums ${s.rank}`}>
            {displayRank}
          </span>
          <SuitIcon suit={card.suit} className={`${s.pipSm} mt-0.5`} />
        </div>
      )}
    </div>
  );
}

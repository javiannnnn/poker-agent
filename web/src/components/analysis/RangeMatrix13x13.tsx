"use client";

import { useState } from "react";
import { handClassCoords, handClassLabel } from "@/lib/poker-engine";
import { BotDecisionAnalysis } from "@/lib/poker-types";

interface RangeMatrix13x13Props {
  analysis: BotDecisionAnalysis;
  fixedMode?: "bot" | "opp";
  compact?: boolean;
}

const SLOT_COLORS = [
  "#14171D", // 0: fold
  "#2E3846", // 1: passive (check/call)
  "rgba(245, 196, 0, 0.50)", // 2: small bet / raise
  "#F5C400", // 3: big bet / overbet
  "#E6ECF5", // 4: all-in
];

const SLOT_LABELS = ["Fold", "Check/Call", "Bet/Raise", "Pot+", "All-In"];

export function RangeMatrix13x13({
  analysis,
  fixedMode,
  compact = false,
}: RangeMatrix13x13Props) {
  const [mode, setMode] = useState<"bot" | "opp">(fixedMode ?? "bot");
  const activeMode = fixedMode ?? mode;

  const botCoords =
    analysis.botCards.length >= 2
      ? handClassCoords(analysis.botCards[0], analysis.botCards[1])
      : { r: 2, c: 3 };

  const [selected, setSelected] = useState<{ r: number; c: number }>(botCoords);

  const selLabel = handClassLabel(selected.r, selected.c);
  const selProbs = analysis.botStrategyMatrix[selected.r]?.[selected.c] ?? [0, 1, 0, 0, 0];
  const selReach = analysis.oppRangeMatrix[selected.r]?.[selected.c] ?? 0;
  const isBotCell = selected.r === botCoords.r && selected.c === botCoords.c;

  const summaryParts = SLOT_LABELS.map((lbl, idx) =>
    selProbs[idx] > 0.01 ? `${lbl} ${(selProbs[idx] * 100).toFixed(0)}%` : null
  )
    .filter(Boolean)
    .join(" · ");

  return (
    <div className="flex flex-col gap-1.5">
      {!fixedMode && (
        <div className="flex items-center justify-between gap-2">
          <span className="font-display text-xs font-bold uppercase tracking-[0.04em] text-[#F2F4F7]">
            {activeMode === "bot" ? "Strategy Matrix" : "Opponent Range"}
          </span>
          <div className="flex gap-4">
            <button
              type="button"
              onClick={() => setMode("bot")}
              className={`py-1 text-xs font-semibold border-b-2 transition-colors cursor-pointer ${
                activeMode === "bot"
                  ? "text-[#F2F4F7] border-[#F5C400]"
                  : "text-[#F2F4F7]/60 border-transparent hover:text-[#F2F4F7]"
              }`}
            >
              Bot Policy
            </button>
            <button
              type="button"
              onClick={() => setMode("opp")}
              className={`py-1 text-xs font-semibold border-b-2 transition-colors cursor-pointer ${
                activeMode === "opp"
                  ? "text-[#F2F4F7] border-[#F5C400]"
                  : "text-[#F2F4F7]/60 border-transparent hover:text-[#F2F4F7]"
              }`}
            >
              Opp Range
            </button>
          </div>
        </div>
      )}

      <div className="grid grid-cols-13 gap-[2px] w-full">
        {Array.from({ length: 13 }).map((_, r) =>
          Array.from({ length: 13 }).map((__, c) => {
            const label = handClassLabel(r, c);
            const isBot = r === botCoords.r && c === botCoords.c;
            const isSel = r === selected.r && c === selected.c;

            let bg = "#14171D";
            let opacity = 1;
            let textCls = "text-[#F2F4F7]";

            if (activeMode === "opp") {
              const w = analysis.oppRangeMatrix[r]?.[c] ?? 0;
              bg = "#F5C400";
              opacity = Number((0.06 + w * 0.86).toFixed(2));
              textCls = w > 0.5 ? "text-[#FFFFFF]" : "text-[#F2F4F7]/50";
            } else {
              const probs = analysis.botStrategyMatrix[r]?.[c] ?? [0, 1, 0, 0, 0];
              const stops: string[] = [];
              let acc = 0;
              for (let i = 0; i < 5; i++) {
                const p = probs[i] ?? 0;
                if (p <= 0.001) continue;
                const start = (acc * 100).toFixed(1);
                acc += p;
                const end = (acc * 100).toFixed(1);
                stops.push(`${SLOT_COLORS[i]} ${start}% ${end}%`);
              }
              bg = stops.length
                ? `linear-gradient(90deg, ${stops.join(", ")})`
                : "#14171D";
              if ((probs[0] ?? 0) >= 0.65) textCls = "text-[#F2F4F7]/50";
            }

            return (
              <button
                key={`${r}-${c}`}
                type="button"
                onClick={() => setSelected({ r, c })}
                style={{ background: bg, opacity }}
                className={`num relative flex items-center justify-center border border-white/[0.06] rounded-[2px] font-bold cursor-pointer transition-transform hover:scale-110 hover:z-10 [text-shadow:0_1px_2px_rgba(0,0,0,0.92)] ${
                  compact ? "aspect-[1/0.78] text-[9px]" : "aspect-[1/0.86] text-[9.5px]"
                } ${textCls} ${
                  isBot
                    ? "outline-2 outline-[#F5C400] z-[6] shadow-[0_0_0_1px_#000]"
                    : isSel
                    ? "outline-2 outline-[#F2F4F7] z-[5]"
                    : ""
                }`}
                title={`${label} · Opp reach ${(
                  (analysis.oppRangeMatrix[r]?.[c] ?? 0) * 100
                ).toFixed(0)}%`}
              >
                {label}
              </button>
            );
          })
        )}
      </div>

      <div className="num flex items-center justify-between gap-2 text-[11px] text-[#F2F4F7]/60 pt-0.5">
        <span>
          <strong className="text-[#F2F4F7]">{selLabel}</strong>
          {isBotCell ? " (Bot)" : ""} · Opp reach {(selReach * 100).toFixed(0)}%
        </span>
        <span className="truncate">{summaryParts || "100% Fold"}</span>
      </div>
    </div>
  );
}

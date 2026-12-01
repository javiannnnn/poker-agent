"use client";

import { useState } from "react";
import { BotDecisionAnalysis } from "@/lib/poker-types";
import { BettingTreeSvg } from "./BettingTreeSvg";
import { RangeMatrix13x13 } from "./RangeMatrix13x13";

interface DecisionModelViewProps {
  analysis: BotDecisionAnalysis;
}

function actionColor(id: string, action: string): string {
  if (action === "fold") return "#14171D";
  if (action === "check" || action === "call") return "#2E3846";
  if (action === "all-in") return "#E6ECF5";
  if (id === "bet-50" || action === "raise") return "rgba(245, 196, 0, 0.50)";
  return "#F5C400";
}

export function DecisionModelView({ analysis }: DecisionModelViewProps) {
  const [selectedActionId, setSelectedActionId] = useState<string>(
    analysis.chosenActionId
  );
  const [riverBranchOverride, setRiverBranchOverride] = useState<string | null>(
    null
  );

  const activeActionId =
    analysis.probabilities.some((p) => p.id === selectedActionId)
      ? selectedActionId
      : analysis.chosenActionId;

  const branches = analysis.riverSubgame?.branches ?? [];
  const activeBranch =
    branches.find((b) => b.id === riverBranchOverride) ??
    branches[branches.length - 1] ??
    null;

  const hist = analysis.runoutHistogram ?? [];
  const maxBin = hist.length > 0 ? Math.max(...hist, 0.01) : 1;
  const activeProbs = analysis.probabilities.filter((p) => p.probability > 0);
  const chosenProb =
    analysis.probabilities.find((p) => p.id === analysis.chosenActionId) ??
    analysis.probabilities[0];
  const markerLeft = Math.min(99, Math.max(1, analysis.rngRoll * 100));

  return (
    <div className="grid grid-cols-1 lg:grid-cols-[1.08fr_0.92fr] gap-5 items-start">
      <div className="flex flex-col gap-3.5">
        <div className="flex items-baseline justify-between gap-2">
          <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
            Betting Tree &amp; Regret
          </h2>
          <span className="num text-[11px] text-[#F2F4F7]/60">
            {analysis.modeLabel} · {analysis.modeDetail}
          </span>
        </div>

        <BettingTreeSvg
          analysis={analysis}
          selectedActionId={activeActionId}
          onSelectAction={setSelectedActionId}
        />

        {analysis.solverMode === "river-subgame" && analysis.riverSubgame ? (
          <div className="pt-3 border-t border-white/[0.08] flex flex-col gap-2.5">
            <div className="flex flex-wrap items-center justify-between gap-2">
              <h3 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
                Hero Equilibrium Response (2-Ply)
              </h3>
              <div className="flex gap-3">
                {branches.map((b) => (
                  <button
                    key={b.id}
                    type="button"
                    onClick={() => setRiverBranchOverride(b.id)}
                    className={`py-1 text-xs font-semibold border-b-2 transition-colors cursor-pointer ${
                      activeBranch?.id === b.id
                        ? "text-[#F2F4F7] border-[#F5C400]"
                        : "text-[#F2F4F7]/60 border-transparent hover:text-[#F2F4F7]"
                    }`}
                  >
                    {b.label}
                  </button>
                ))}
              </div>
            </div>
            {activeBranch && (
              <div className="grid grid-cols-3 gap-2">
                {activeBranch.responses.map((hr) => (
                  <div
                    key={hr.label}
                    className="p-2 border border-white/[0.08] rounded-[3px]"
                  >
                    <div className="num font-bold text-[11.5px] text-[#F2F4F7]">
                      Hero {hr.label} · {hr.pct}%
                    </div>
                    <div className="text-[11px] text-[#F2F4F7]/45 mt-0.5">
                      {hr.note}
                    </div>
                  </div>
                ))}
              </div>
            )}
          </div>
        ) : (
          <div className="pt-3 border-t border-white/[0.08] flex flex-col gap-2">
            <div className="flex items-baseline justify-between gap-2">
              <h3 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
                Off-Tree Translation &amp; Equity Distribution
              </h3>
              <span className="num text-[11px] text-[#F2F4F7]/60">
                N#{analysis.nodeId} · B#{analysis.bucketId ?? 0}/
                {analysis.bucketTotal ?? 1000}
              </span>
            </div>

            <div className="num text-[11.5px] text-[#F2F4F7]/65">
              {analysis.offTreeTranslation.triggered ? (
                <>
                  <strong className="text-[#F5C400]">translate_low_prob:</strong>{" "}
                  Hero {analysis.offTreeTranslation.realToken} (
                  {analysis.offTreeTranslation.realFrac}) →{" "}
                  {analysis.offTreeTranslation.lowPct}%{" "}
                  {analysis.offTreeTranslation.lowLabel} /{" "}
                  {analysis.offTreeTranslation.highPct}%{" "}
                  {analysis.offTreeTranslation.highLabel}
                </>
              ) : (
                <>
                  <strong className="text-[#F5C400]">Tree lookup:</strong>{" "}
                  {analysis.offTreeTranslation.note}
                </>
              )}
            </div>

            {hist.length > 0 && (
              <>
                <div className="text-[11px] text-[#F2F4F7]/45">
                  30-bin runout equity distribution · peers:{" "}
                  {analysis.peerHands.join(", ")}
                </div>
                <svg
                  viewBox="0 0 320 68"
                  className="w-full h-auto block"
                  role="img"
                  aria-label="30-bin runout equity distribution"
                >
                  {hist.map((v, i) => {
                    const bw = 320 / hist.length;
                    const bh = Math.max(2, (v / maxBin) * 50);
                    const x = i * bw + 1;
                    const y = 54 - bh;
                    return (
                      <rect
                        key={i}
                        x={x.toFixed(1)}
                        y={y.toFixed(1)}
                        width={(bw - 2).toFixed(1)}
                        height={bh.toFixed(1)}
                        rx="1"
                        fill={i >= 21 ? "#F5C400" : "#2E3846"}
                        opacity={i >= 21 ? 0.95 : 0.9}
                      />
                    );
                  })}
                  <text
                    x="2"
                    y="66"
                    fill="rgba(242,244,247,0.42)"
                    fontSize="8.5"
                  >
                    0% equity
                  </text>
                  <text
                    x="160"
                    y="66"
                    textAnchor="middle"
                    fill="rgba(242,244,247,0.42)"
                    fontSize="8.5"
                  >
                    50%
                  </text>
                  <text
                    x="318"
                    y="66"
                    textAnchor="end"
                    fill="rgba(242,244,247,0.42)"
                    fontSize="8.5"
                  >
                    100%
                  </text>
                </svg>
              </>
            )}
          </div>
        )}
      </div>

      <div className="lg:border-l lg:border-white/[0.08] lg:pl-5 flex flex-col gap-3">
        <RangeMatrix13x13 analysis={analysis} compact />

        <div className="pt-3 border-t border-white/[0.08] flex flex-col gap-2">
          <div className="flex items-baseline justify-between gap-2">
            <h3 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
              Action Policy, Regret &amp; EV
            </h3>
            <span className="num text-[11px] text-[#F2F4F7]/60">
              {analysis.spotType} · ΔEV {analysis.evGapBb.toFixed(2)} BB
            </span>
          </div>

          <div className="num grid grid-cols-[92px_44px_56px_60px_1fr] gap-2 px-1.5 pb-1 border-b border-white/[0.08] text-[10px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/40">
            <span>Action</span>
            <span className="text-right">Freq</span>
            <span className="text-right">Regret</span>
            <span className="text-right">EV</span>
            <span>Fold / SD</span>
          </div>

          <div className="flex flex-col gap-0.5">
            {analysis.probabilities.map((p) => {
              const col = actionColor(p.id, p.action);
              const isChosen = p.id === analysis.chosenActionId;
              const isSel = p.id === activeActionId;
              return (
                <div
                  key={p.id}
                  onClick={() => setSelectedActionId(p.id)}
                  className={`num grid grid-cols-[92px_44px_56px_60px_1fr] items-center gap-2 p-1.5 rounded-[3px] text-[11.5px] border-l-2 cursor-pointer ${
                    isChosen
                      ? "bg-white/[0.04] border-[#F5C400]"
                      : isSel
                      ? "bg-white/[0.02] border-white/40"
                      : "border-transparent"
                  } ${p.purified ? "opacity-40" : ""}`}
                >
                  <div className="flex items-center gap-1.5 font-semibold truncate">
                    <span
                      className="w-[7px] h-[7px] rounded-[1px] shrink-0"
                      style={{ backgroundColor: col }}
                    />
                    <span className="truncate">{p.label}</span>
                  </div>
                  <div className="font-bold text-right">
                    {p.purified ? "0%*" : `${(p.probability * 100).toFixed(0)}%`}
                  </div>
                  <div
                    className={`text-right ${
                      p.regretBb >= 0 ? "text-[#F5C400]" : "text-[#F2F4F7]/60"
                    }`}
                  >
                    {p.regretBb >= 0
                      ? `+${p.regretBb.toFixed(2)}`
                      : p.regretBb.toFixed(2)}
                  </div>
                  <div className="text-right font-semibold">
                    {p.evBb >= 0 ? `+${p.evBb.toFixed(2)}` : p.evBb.toFixed(2)}{" "}
                    BB
                  </div>
                  <div>
                    <div className="h-1.5 rounded-[2px] bg-white/[0.07] overflow-hidden flex">
                      <div
                        style={{
                          width: `${p.foldEqPct}%`,
                          backgroundColor: "#F5C400",
                        }}
                      />
                      <div
                        style={{
                          width: `${p.showdownEqPct}%`,
                          backgroundColor: "#2E3846",
                        }}
                      />
                    </div>
                    <div className="text-[9.5px] text-[#F2F4F7]/45 mt-0.5 flex justify-between">
                      <span>F {p.foldEqPct.toFixed(0)}%</span>
                      <span>SD {p.showdownEqPct.toFixed(0)}%</span>
                    </div>
                  </div>
                </div>
              );
            })}
          </div>

          <div className="flex flex-col gap-1 pt-1">
            <div className="flex justify-between items-center text-[11.5px]">
              <span className="num">
                RNG sample u = <strong>{analysis.rngRoll.toFixed(3)}</strong>
              </span>
              <span className="num font-bold text-[#F5C400]">
                → {chosenProb?.token} ({chosenProb?.label})
              </span>
            </div>
            <div className="relative py-1">
              <div className="flex h-[18px] rounded-[2px] overflow-hidden border border-white/[0.08]">
                {activeProbs.map((a) => {
                  const col = actionColor(a.id, a.action);
                  const isHit = a.id === analysis.chosenActionId;
                  const darkText =
                    a.action === "all-in" ||
                    (a.action === "bet" && a.id !== "bet-50");
                  return (
                    <div
                      key={a.id}
                      style={{
                        width: `${(a.probability * 100).toFixed(1)}%`,
                        backgroundColor: col,
                        color: darkText ? "#0D0A02" : "#F2F4F7",
                      }}
                      className={`num flex items-center justify-center text-[10px] font-bold whitespace-nowrap overflow-hidden ${
                        isHit ? "shadow-[inset_0_0_0_1px_#FFFFFF]" : "opacity-85"
                      }`}
                    >
                      {a.probability >= 0.14 &&
                        `${a.label} ${(a.probability * 100).toFixed(0)}%`}
                    </div>
                  );
                })}
              </div>
              <div
                className="absolute top-0 bottom-0 w-0.5 bg-white pointer-events-none -translate-x-1/2"
                style={{ left: `${markerLeft.toFixed(1)}%` }}
              />
            </div>
          </div>

          <p className="text-[11px] leading-relaxed text-[#F2F4F7]/60">
            {analysis.summary}
          </p>
        </div>
      </div>
    </div>
  );
}

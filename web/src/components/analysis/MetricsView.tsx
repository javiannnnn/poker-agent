"use client";

import { useMemo, useState } from "react";
import { BIG_BLIND } from "@/lib/poker-engine";
import { BotDecisionAnalysis, SessionStats } from "@/lib/poker-types";

interface MetricsViewProps {
  analyses: BotDecisionAnalysis[];
  stats: SessionStats;
  onInspectDecision: (id: string) => void;
}

const SUIT_GLYPH: Record<string, string> = {
  s: "♠",
  h: "♥",
  d: "♦",
  c: "♣",
};

export function MetricsView({
  analyses,
  stats,
  onInspectDecision,
}: MetricsViewProps) {
  const decisionPoints = useMemo(
    () => [...analyses].slice(0, 24).reverse(),
    [analyses]
  );
  const netPoints = useMemo(() => stats.equityCurve.slice(-24), [stats.equityCurve]);

  const [convIdx, setConvIdx] = useState<number | null>(null);
  const [netIdx, setNetIdx] = useState<number | null>(null);

  const botWinPct =
    stats.handsPlayed > 0
      ? `${((stats.botWins / stats.handsPlayed) * 100).toFixed(0)}%`
      : "--";
  const bbPer100 =
    stats.handsPlayed > 0
      ? ((stats.botNetChips / BIG_BLIND / stats.handsPlayed) * 100).toFixed(1)
      : "--";
  const showdownWinPct =
    stats.showdownsReached > 0
      ? `${((stats.botShowdownWins / stats.showdownsReached) * 100).toFixed(0)}%`
      : "--";
  const foldWinShare =
    stats.botWins > 0
      ? `${((stats.botFoldWins / stats.botWins) * 100).toFixed(0)}%`
      : "--";
  const avgConviction =
    analyses.length > 0
      ? `${Math.round(
          analyses.reduce((acc, a) => acc + a.policyConviction, 0) / analyses.length
        )}%`
      : "--";

  const w = 620;
  const h = 132;
  const padL = 34;
  const padR = 12;
  const padT = 12;
  const padB = 18;
  const innerW = w - padL - padR;
  const innerH = h - padT - padB;

  const activeConvIdx =
    convIdx !== null && decisionPoints[convIdx]
      ? convIdx
      : Math.max(0, decisionPoints.length - 1);
  const activeConv = decisionPoints[activeConvIdx] ?? null;

  const convX = (i: number) =>
    decisionPoints.length <= 1
      ? padL + innerW / 2
      : padL + (i / (decisionPoints.length - 1)) * innerW;
  const convY = (pct: number) =>
    padT + (1 - Math.max(0, Math.min(100, pct)) / 100) * innerH;

  const convPath = decisionPoints
    .map(
      (p, i) =>
        `${i === 0 ? "M" : "L"} ${convX(i).toFixed(1)} ${convY(
          p.policyConviction
        ).toFixed(1)}`
    )
    .join(" ");
  const winPath = decisionPoints
    .map(
      (p, i) =>
        `${i === 0 ? "M" : "L"} ${convX(i).toFixed(1)} ${convY(p.winPct).toFixed(
          1
        )}`
    )
    .join(" ");

  const activeNetIdx =
    netIdx !== null && netPoints[netIdx]
      ? netIdx
      : Math.max(0, netPoints.length - 1);
  const activeNet = netPoints[activeNetIdx] ?? null;

  const netVals = netPoints.map((p) => p.cumulativeBb);
  const minNet = Math.min(0, ...netVals) - 4;
  const maxNet = Math.max(0, ...netVals) + 4;
  const netX = (i: number) =>
    netPoints.length <= 1
      ? padL + innerW / 2
      : padL + (i / (netPoints.length - 1)) * innerW;
  const netY = (v: number) =>
    padT + (1 - (v - minNet) / (maxNet - minNet || 1)) * innerH;
  const netPath = netPoints
    .map(
      (p, i) =>
        `${i === 0 ? "M" : "L"} ${netX(i).toFixed(1)} ${netY(
          p.cumulativeBb
        ).toFixed(1)}`
    )
    .join(" ");

  const streetRows = (["preflop", "flop", "turn", "river"] as const).map(
    (st) => {
      const d = stats.streetStats[st];
      const aggPct =
        d.decisions > 0 ? Math.round((d.aggressions / d.decisions) * 100) : 0;
      return {
        label: st[0].toUpperCase() + st.slice(1),
        decisions: d.decisions,
        aggPct,
        netBb: d.netBb,
      };
    }
  );
  const maxAbsNet = Math.max(1, ...streetRows.map((r) => Math.abs(r.netBb)));

  return (
    <div className="flex flex-col gap-4">
      <section
        aria-label="Session summary metrics"
        className="grid grid-cols-2 sm:grid-cols-3 lg:grid-cols-6 gap-3 pb-3 border-b border-white/[0.08]"
      >
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Hands Played
          </div>
          <div className="font-display num text-sm font-bold mt-0.5">
            {stats.handsPlayed}
          </div>
        </div>
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Bot Win %
          </div>
          <div className="font-display num text-sm font-bold mt-0.5">
            {botWinPct}
          </div>
        </div>
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Winrate
          </div>
          <div className="font-display num text-sm font-bold mt-0.5 text-[#F5C400]">
            {bbPer100 === "--"
              ? "--"
              : `${Number(bbPer100) >= 0 ? "+" : ""}${bbPer100} BB/100`}
          </div>
        </div>
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Showdown Win
          </div>
          <div className="font-display num text-sm font-bold mt-0.5">
            {showdownWinPct}
          </div>
        </div>
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Fold Win Share
          </div>
          <div className="font-display num text-sm font-bold mt-0.5">
            {foldWinShare}
          </div>
        </div>
        <div>
          <div className="text-[10px] font-semibold uppercase tracking-[0.07em] text-[#F2F4F7]/40">
            Avg Conviction
          </div>
          <div className="font-display num text-sm font-bold mt-0.5">
            {avgConviction}
          </div>
        </div>
      </section>

      <section className="grid grid-cols-1 lg:grid-cols-2 gap-6">
        <div className="flex flex-col gap-2">
          <div className="flex items-baseline justify-between gap-2">
            <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
              Conviction (1 − H/Hmax) &amp; Win Rate
            </h2>
            <span className="num text-[11px] text-[#F2F4F7]/60">
              {activeConv
                ? `H#${activeConv.handNumber} ${activeConv.street.toUpperCase()} (${activeConv.handClass}) · Conv ${activeConv.policyConviction}% · Win ${activeConv.winPct.toFixed(0)}%`
                : "No decisions yet"}
            </span>
          </div>
          <div className="flex gap-3.5 text-[11px] text-[#F2F4F7]/60">
            <span className="flex items-center gap-1.5">
              <span className="inline-block w-2.5 h-[2px] bg-[#F5C400]" />
              Win Rate P(win)
            </span>
            <span className="flex items-center gap-1.5">
              <span className="inline-block w-2.5 h-[2px] bg-[#9AA6B8]" />
              Policy Conviction
            </span>
          </div>

          <svg
            viewBox={`0 0 ${w} ${h}`}
            className="w-full h-auto block select-none"
            onMouseLeave={() => setConvIdx(null)}
            role="img"
            aria-label="Conviction and win rate line graph"
          >
            {[25, 50, 75].map((tick) => {
              const y = convY(tick);
              return (
                <g key={tick}>
                  <line
                    x1={padL}
                    y1={y}
                    x2={w - padR}
                    y2={y}
                    stroke="rgba(255,255,255,0.06)"
                    strokeDasharray="3 3"
                  />
                  <text
                    x={padL - 6}
                    y={y + 3}
                    textAnchor="end"
                    fill="rgba(242,244,247,0.42)"
                    fontSize="9"
                  >
                    {tick}%
                  </text>
                </g>
              );
            })}
            {activeConv && (
              <line
                x1={convX(activeConvIdx)}
                y1={padT}
                x2={convX(activeConvIdx)}
                y2={padT + innerH}
                stroke="rgba(255,255,255,0.18)"
              />
            )}
            {decisionPoints.length > 1 && (
              <>
                <path
                  d={convPath}
                  fill="none"
                  stroke="#9AA6B8"
                  strokeWidth="1.5"
                />
                <path
                  d={winPath}
                  fill="none"
                  stroke="#F5C400"
                  strokeWidth="1.8"
                />
              </>
            )}
            {decisionPoints.map((p, i) => {
              const cx = convX(i);
              const isAct = i === activeConvIdx;
              return (
                <g
                  key={p.id}
                  onMouseEnter={() => setConvIdx(i)}
                  onClick={() => onInspectDecision(p.id)}
                  className="cursor-pointer"
                >
                  <rect
                    x={cx - 14}
                    y={padT}
                    width="28"
                    height={innerH}
                    fill="transparent"
                  />
                  <rect
                    x={cx - (isAct ? 3 : 1.8)}
                    y={convY(p.policyConviction) - (isAct ? 3 : 1.8)}
                    width={isAct ? 6 : 3.6}
                    height={isAct ? 6 : 3.6}
                    rx="1"
                    fill="#9AA6B8"
                  />
                  <rect
                    x={cx - (isAct ? 3 : 1.8)}
                    y={convY(p.winPct) - (isAct ? 3 : 1.8)}
                    width={isAct ? 6 : 3.6}
                    height={isAct ? 6 : 3.6}
                    rx="1"
                    fill="#F5C400"
                  />
                </g>
              );
            })}
          </svg>
        </div>

        <div className="lg:border-l lg:border-white/[0.08] lg:pl-5 flex flex-col gap-2">
          <div className="flex items-baseline justify-between gap-2">
            <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
              Session Cumulative Net BB
            </h2>
            <span className="num text-[11px] text-[#F2F4F7]/60">
              {activeNet
                ? `H#${activeNet.handNumber} · Δ ${activeNet.deltaBb >= 0 ? "+" : ""}${activeNet.deltaBb.toFixed(1)} BB · Cum ${activeNet.cumulativeBb >= 0 ? "+" : ""}${activeNet.cumulativeBb.toFixed(1)} BB`
                : "No completed hands yet"}
            </span>
          </div>
          <div className="text-[11px] text-[#F2F4F7]/60">
            Cumulative big blinds across completed hands
          </div>

          <svg
            viewBox={`0 0 ${w} ${h}`}
            className="w-full h-auto block select-none"
            onMouseLeave={() => setNetIdx(null)}
            role="img"
            aria-label="Session net BB line graph"
          >
            <line
              x1={padL}
              y1={netY(0)}
              x2={w - padR}
              y2={netY(0)}
              stroke="rgba(255,255,255,0.14)"
              strokeDasharray="4 4"
            />
            <text
              x={padL - 6}
              y={netY(0) + 3}
              textAnchor="end"
              fill="rgba(242,244,247,0.42)"
              fontSize="9"
            >
              0
            </text>
            {activeNet && (
              <line
                x1={netX(activeNetIdx)}
                y1={padT}
                x2={netX(activeNetIdx)}
                y2={padT + innerH}
                stroke="rgba(255,255,255,0.18)"
              />
            )}
            {netPoints.length > 1 && (
              <path
                d={netPath}
                fill="none"
                stroke="#F5C400"
                strokeWidth="1.8"
              />
            )}
            {netPoints.map((p, i) => {
              const cx = netX(i);
              const isAct = i === activeNetIdx;
              return (
                <g key={p.handNumber} onMouseEnter={() => setNetIdx(i)}>
                  <rect
                    x={cx - 14}
                    y={padT}
                    width="28"
                    height={innerH}
                    fill="transparent"
                  />
                  <rect
                    x={cx - (isAct ? 3 : 2)}
                    y={netY(p.cumulativeBb) - (isAct ? 3 : 2)}
                    width={isAct ? 6 : 4}
                    height={isAct ? 6 : 4}
                    rx="1"
                    fill="#F5C400"
                  />
                </g>
              );
            })}
          </svg>
        </div>
      </section>

      <section className="grid grid-cols-1 lg:grid-cols-2 gap-6 pt-3 border-t border-white/[0.08]">
        <div className="flex flex-col gap-2.5">
          <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
            Street Breakdown &amp; Aggression
          </h2>
          <table className="w-full text-[11.5px] border-collapse">
            <thead>
              <tr className="border-b border-white/[0.08] text-[10px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/40">
                <th className="text-left py-1.5 px-1.5">Street</th>
                <th className="text-left py-1.5 px-1.5">Decisions</th>
                <th className="text-left py-1.5 px-1.5">Aggression %</th>
                <th className="text-left py-1.5 px-1.5">Net BB</th>
                <th className="text-left py-1.5 px-1.5">Contribution</th>
              </tr>
            </thead>
            <tbody>
              {streetRows.map((row) => (
                <tr
                  key={row.label}
                  className="border-b border-white/[0.04] num"
                >
                  <td className="py-1.5 px-1.5 font-semibold">{row.label}</td>
                  <td className="py-1.5 px-1.5">{row.decisions}</td>
                  <td className="py-1.5 px-1.5">{row.aggPct}%</td>
                  <td
                    className={`py-1.5 px-1.5 font-bold ${
                      row.netBb >= 0 ? "text-[#F5C400]" : "text-[#F2F4F7]/60"
                    }`}
                  >
                    {row.netBb >= 0 ? `+${row.netBb.toFixed(1)}` : row.netBb.toFixed(1)}{" "}
                    BB
                  </td>
                  <td className="py-1.5 px-1.5 w-36">
                    <div className="h-1.5 rounded-[2px] bg-white/[0.07] overflow-hidden">
                      <div
                        className="h-full"
                        style={{
                          width: `${Math.round(
                            (Math.abs(row.netBb) / maxAbsNet) * 100
                          )}%`,
                          backgroundColor:
                            row.netBb >= 0 ? "#F5C400" : "#2E3846",
                        }}
                      />
                    </div>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>

        <div className="lg:border-l lg:border-white/[0.08] lg:pl-5 flex flex-col gap-2.5">
          <div className="flex items-baseline justify-between">
            <h2 className="font-display text-xs font-bold uppercase tracking-[0.04em]">
              Recent Decisions
            </h2>
            <span className="text-[11px] text-[#F2F4F7]/40">
              Click a row to inspect in Decision Model
            </span>
          </div>
          <table className="w-full text-[11.5px] border-collapse">
            <thead>
              <tr className="border-b border-white/[0.08] text-[10px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/40">
                <th className="text-left py-1.5 px-1.5">Hand</th>
                <th className="text-left py-1.5 px-1.5">Street</th>
                <th className="text-left py-1.5 px-1.5">Cards</th>
                <th className="text-left py-1.5 px-1.5">Action</th>
                <th className="text-left py-1.5 px-1.5">Freq</th>
                <th className="text-left py-1.5 px-1.5">EV</th>
                <th className="text-left py-1.5 px-1.5">P(win)</th>
              </tr>
            </thead>
            <tbody>
              {analyses.slice(0, 6).map((a) => {
                const chosen =
                  a.probabilities.find((p) => p.id === a.chosenActionId) ??
                  a.probabilities[0];
                const cardsStr = a.botCards
                  .map((c) => `${c.rank}${SUIT_GLYPH[c.suit]}`)
                  .join(" ");
                return (
                  <tr
                    key={a.id}
                    onClick={() => onInspectDecision(a.id)}
                    className="border-b border-white/[0.04] num hover:bg-white/[0.04] cursor-pointer"
                  >
                    <td className="py-1.5 px-1.5">H#{a.handNumber}</td>
                    <td className="py-1.5 px-1.5 uppercase">{a.street}</td>
                    <td className="py-1.5 px-1.5">{cardsStr}</td>
                    <td className="py-1.5 px-1.5 font-bold text-[#F5C400]">
                      {chosen?.token ?? a.chosenAction}
                    </td>
                    <td className="py-1.5 px-1.5">
                      {chosen ? `${(chosen.probability * 100).toFixed(0)}%` : "--"}
                    </td>
                    <td className="py-1.5 px-1.5">
                      {chosen
                        ? `${chosen.evBb >= 0 ? "+" : ""}${chosen.evBb.toFixed(2)}`
                        : "--"}
                    </td>
                    <td className="py-1.5 px-1.5">{a.winPct.toFixed(0)}%</td>
                  </tr>
                );
              })}
              {analyses.length === 0 && (
                <tr>
                  <td
                    colSpan={7}
                    className="py-4 text-center text-[#F2F4F7]/40"
                  >
                    Play a hand on / to populate decision history.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </section>
    </div>
  );
}

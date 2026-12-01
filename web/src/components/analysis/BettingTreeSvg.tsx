"use client";

import { BotDecisionAnalysis } from "@/lib/poker-types";

interface BettingTreeSvgProps {
  analysis: BotDecisionAnalysis;
  selectedActionId: string;
  onSelectAction: (id: string) => void;
}

export function BettingTreeSvg({
  analysis,
  selectedActionId,
  onSelectAction,
}: BettingTreeSvgProps) {
  const hist = analysis.actionHistory.slice(-4);
  const branches = analysis.probabilities;
  const width = 620;
  const height = 224;
  const infoX = hist.length === 0 ? 118 : 210;
  const infoY = height / 2;
  const startX = 28;
  const span = hist.length > 0 ? (infoX - startX - 46) / hist.length : 0;
  const leafX = 432;
  const padT = 24;
  const padB = 24;
  const usableH = height - padT - padB;
  const leafY = (idx: number) =>
    branches.length <= 1
      ? infoY
      : padT + (idx / (branches.length - 1)) * usableH;

  const nodeTitle =
    analysis.bucketId !== null ? `N#${analysis.nodeId}` : "RIVER";
  const nodeSub =
    analysis.bucketId !== null ? `B#${analysis.bucketId}` : "200 DCFR";

  return (
    <svg
      viewBox={`0 0 ${width} ${height}`}
      className="w-full h-auto block select-none"
      role="img"
      aria-label="Betting tree and counterfactual regret graph"
    >
      {hist.length === 0 ? (
        <g>
          <rect
            x={startX - 3}
            y={infoY - 3}
            width="6"
            height="6"
            rx="1"
            fill="#64748b"
          />
          <text
            x={startX}
            y={infoY + 15}
            textAnchor="middle"
            fill="rgba(242,244,247,0.42)"
            fontSize="8.5"
          >
            ROOT
          </text>
          <line
            x1={startX + 4}
            y1={infoY}
            x2={infoX - 44}
            y2={infoY}
            stroke="rgba(255,255,255,0.22)"
            strokeWidth="1.2"
          />
        </g>
      ) : (
        hist.map((step, i) => {
          const x1 = startX + i * span;
          const x2 = i === hist.length - 1 ? infoX - 44 : startX + (i + 1) * span;
          const mid = (x1 + x2) / 2;
          const isBot = step.actor === "bot";
          const edgeCol = step.offTree ? "#F5C400" : "rgba(255,255,255,0.22)";
          return (
            <g key={`${step.token}-${i}`}>
              <rect
                x={x1 - 3}
                y={infoY - 3}
                width="6"
                height="6"
                rx="1"
                fill={isBot ? "#F5C400" : "#64748b"}
              />
              {i === 0 && (
                <text
                  x={x1}
                  y={infoY + 15}
                  textAnchor="middle"
                  fill="rgba(242,244,247,0.42)"
                  fontSize="8.5"
                >
                  ROOT
                </text>
              )}
              <line
                x1={x1 + 4}
                y1={infoY}
                x2={x2 - 4}
                y2={infoY}
                stroke={edgeCol}
                strokeWidth={step.offTree ? 1.6 : 1.2}
              />
              <text
                x={mid}
                y={infoY - 7}
                textAnchor="middle"
                fill={step.offTree ? "#F5C400" : "rgba(242,244,247,0.75)"}
                fontSize="9.5"
                fontWeight="600"
              >
                {step.token}
              </text>
            </g>
          );
        })
      )}

      {branches.map((act, idx) => {
        const ly = leafY(idx);
        const isChosen = act.id === analysis.chosenActionId;
        const isSelected = act.id === selectedActionId;
        const sw = Math.max(1.1, 1 + act.probability * 2.8);
        const strokeCol = isChosen
          ? "#F5C400"
          : isSelected
          ? "#F2F4F7"
          : act.regretBb >= -0.05
          ? "rgba(242,244,247,0.34)"
          : "rgba(242,244,247,0.14)";
        const bx1 = infoX + 44;
        const c1x = bx1 + 48;
        const c2x = leafX - 48;
        const pathD = `M ${bx1} ${infoY} C ${c1x} ${infoY}, ${c2x} ${ly}, ${leafX} ${ly}`;
        const labelX = (bx1 + leafX) / 2 - 4;
        const labelY = (infoY + ly) / 2 - 5;
        const regStr = (act.regretBb >= 0 ? "+" : "") + act.regretBb.toFixed(2);
        const evStr = (act.evBb >= 0 ? "+" : "") + act.evBb.toFixed(2) + "bb";

        return (
          <g
            key={act.id}
            onClick={() => onSelectAction(act.id)}
            className="cursor-pointer"
          >
            <path
              d={pathD}
              fill="none"
              stroke={strokeCol}
              strokeWidth={sw}
              strokeDasharray={act.purified ? "4 4" : undefined}
              opacity={act.purified ? 0.45 : 0.92}
            />
            <rect
              x={labelX - 30}
              y={labelY - 8}
              width="60"
              height="12"
              rx="2"
              fill="#07080A"
            />
            <text
              x={labelX}
              y={labelY + 1}
              textAnchor="middle"
              fill={isChosen ? "#F5C400" : "rgba(242,244,247,0.75)"}
              fontSize="9.5"
              fontWeight="600"
            >
              {act.token} · {(act.probability * 100).toFixed(0)}%
            </text>
            <rect
              x={leafX}
              y={ly - 17}
              width="176"
              height="34"
              rx="3"
              fill={isSelected ? "#151820" : "#0C0E12"}
              stroke={
                isChosen
                  ? "#F5C400"
                  : isSelected
                  ? "#F2F4F7"
                  : "rgba(255,255,255,0.14)"
              }
              strokeWidth={isChosen || isSelected ? 1.4 : 1}
            />
            <text
              x={leafX + 8}
              y={ly - 2}
              fill={isChosen ? "#F5C400" : "#F2F4F7"}
              fontSize="10.5"
              fontWeight="700"
            >
              {act.label}
            </text>
            <text
              x={leafX + 168}
              y={ly - 2}
              textAnchor="end"
              fill="#F2F4F7"
              fontSize="10"
              fontWeight="600"
            >
              {act.winPct.toFixed(0)}% win
            </text>
            <text
              x={leafX + 8}
              y={ly + 11}
              fill={act.regretBb >= 0 ? "#F5C400" : "rgba(242,244,247,0.52)"}
              fontSize="9"
            >
              R {regStr}
            </text>
            <text
              x={leafX + 168}
              y={ly + 11}
              textAnchor="end"
              fill="rgba(242,244,247,0.58)"
              fontSize="9"
            >
              EV {evStr}
            </text>
          </g>
        );
      })}

      <rect
        x={infoX - 44}
        y={infoY - 22}
        width="88"
        height="44"
        rx="3"
        fill="#101319"
        stroke="#F5C400"
        strokeWidth="1.4"
      />
      <text
        x={infoX}
        y={infoY - 4}
        textAnchor="middle"
        fill="#F5C400"
        fontSize="10.5"
        fontWeight="700"
      >
        {nodeTitle}
      </text>
      <text
        x={infoX}
        y={infoY + 10}
        textAnchor="middle"
        fill="#F2F4F7"
        fontSize="9.5"
      >
        {nodeSub}
      </text>
    </svg>
  );
}

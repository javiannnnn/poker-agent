"use client";

import { useEffect, useMemo, useState } from "react";
import { useGame } from "@/lib/game-context";
import { DecisionModelView } from "@/components/analysis/DecisionModelView";
import { GameStateView } from "@/components/analysis/GameStateView";
import { LiveTableStrip } from "@/components/analysis/LiveTableStrip";
import { MetricsView } from "@/components/analysis/MetricsView";

type AnalysisPageTab = "metrics" | "decision" | "state";

export default function AnalysisPage() {
  const {
    hydrated,
    game,
    analyses,
    stats,
    selectedAnalysisId,
    setSelectedAnalysisId,
    backendStatus,
  } = useGame();

  const [pageTab, setPageTab] = useState<AnalysisPageTab>("decision");
  const [autoFollow, setAutoFollow] = useState(true);
  const [revealHero, setRevealHero] = useState(false);

  const activeIndex = useMemo(() => {
    if (analyses.length === 0) return -1;
    if (autoFollow) return 0;
    const idx = analyses.findIndex((a) => a.id === selectedAnalysisId);
    return idx >= 0 ? idx : 0;
  }, [analyses, autoFollow, selectedAnalysisId]);

  const active = activeIndex >= 0 ? analyses[activeIndex] : null;

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const tag = (e.target as HTMLElement | null)?.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA") return;
      const k = e.key.toLowerCase();
      if (k === "q") setPageTab("metrics");
      else if (k === "w") setPageTab("decision");
      else if (k === "e") setPageTab("state");
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, []);

  if (!hydrated) {
    return (
      <div className="min-h-screen flex items-center justify-center bg-[#07080A] text-xs text-[#F2F4F7]/50">
        Loading analysis console…
      </div>
    );
  }

  const selectDecision = (id: string) => {
    setAutoFollow(false);
    setSelectedAnalysisId(id);
  };

  const stepDecision = (delta: number) => {
    if (analyses.length === 0) return;
    const nextIdx = Math.max(0, Math.min(analyses.length - 1, activeIndex + delta));
    selectDecision(analyses[nextIdx].id);
  };

  const handleInspectFromMetrics = (id: string) => {
    selectDecision(id);
    setPageTab("decision");
  };

  const tabs: { id: AnalysisPageTab; label: string }[] = [
    { id: "metrics", label: "Metrics" },
    { id: "decision", label: "Decision Model" },
    { id: "state", label: "Game State" },
  ];

  return (
    <div className="min-h-screen bg-[#07080A] text-[#F2F4F7]">
      <div className="max-w-[1440px] mx-auto px-5 pb-5 flex flex-col gap-3">
        <nav
          aria-label="Analysis navigation"
          className="flex flex-wrap items-center justify-between gap-3 border-b border-white/[0.08] min-h-[44px]"
        >
          <div className="flex items-stretch gap-1">
            {tabs.map((t) => (
              <button
                key={t.id}
                type="button"
                onClick={() => setPageTab(t.id)}
                className={`px-3 py-2.5 text-xs font-semibold border-b-2 transition-colors cursor-pointer ${
                  pageTab === t.id
                    ? "text-[#F2F4F7] border-[#F5C400]"
                    : "text-[#F2F4F7]/60 border-transparent hover:text-[#F2F4F7]"
                }`}
              >
                {t.label}
              </button>
            ))}
          </div>

          <div className="flex flex-wrap items-center gap-2 py-1.5">
            <span className="num text-[10.5px] font-semibold uppercase tracking-[0.06em] text-[#F2F4F7]/45 mr-1">
              {backendStatus === "connected" ? "Live Engine" : "Demo Sim"}
            </span>

            {analyses.length > 0 && (
              <div className="flex items-center border border-white/[0.08] rounded-[3px] text-[11px] num">
                <button
                  type="button"
                  disabled={activeIndex >= analyses.length - 1}
                  onClick={() => stepDecision(1)}
                  className="px-2 py-1 text-[#F2F4F7]/65 disabled:opacity-30 cursor-pointer"
                  aria-label="Older decision"
                >
                  ‹
                </button>
                <span className="px-1.5 text-[#F2F4F7]">
                  {activeIndex + 1}/{analyses.length}
                </span>
                <button
                  type="button"
                  disabled={activeIndex <= 0}
                  onClick={() => stepDecision(-1)}
                  className="px-2 py-1 text-[#F2F4F7]/65 disabled:opacity-30 cursor-pointer"
                  aria-label="Newer decision"
                >
                  ›
                </button>
              </div>
            )}

            <button
              type="button"
              onClick={() => setAutoFollow((v) => !v)}
              className={`px-2.5 py-1 rounded-[3px] text-[11px] font-semibold border transition-colors cursor-pointer ${
                autoFollow
                  ? "border-[#F5C400] text-[#F5C400]"
                  : "border-white/[0.08] text-[#F2F4F7]/60 hover:text-[#F2F4F7]"
              }`}
            >
              Live
            </button>

            <button
              type="button"
              onClick={() => setRevealHero((v) => !v)}
              className={`px-2.5 py-1 rounded-[3px] text-[11px] font-semibold border transition-colors cursor-pointer ${
                revealHero
                  ? "border-[#F5C400] text-[#F5C400]"
                  : "border-white/[0.08] text-[#F2F4F7]/60 hover:text-[#F2F4F7]"
              }`}
            >
              {revealHero ? "Hide Hero" : "Reveal"}
            </button>
          </div>
        </nav>

        {pageTab !== "state" && (
          <LiveTableStrip game={game} active={active} revealHero={revealHero} />
        )}

        {pageTab === "metrics" && (
          <MetricsView
            analyses={analyses}
            stats={stats}
            onInspectDecision={handleInspectFromMetrics}
          />
        )}

        {pageTab === "decision" &&
          (active ? (
            <DecisionModelView analysis={active} />
          ) : (
            <div className="py-16 text-center flex flex-col items-center gap-1.5">
              <h1 className="font-display text-sm font-semibold text-[#F2F4F7]">
                Waiting for first bot decision
              </h1>
              <p className="text-xs text-[#F2F4F7]/50 max-w-md">
                Play a hand on the table tab (/). Every bot decision syncs here
                live as a read-only mirror.
              </p>
            </div>
          ))}

        {pageTab === "state" &&
          (active ? (
            <GameStateView
              game={game}
              analysis={active}
              revealHero={revealHero}
            />
          ) : (
            <div className="py-16 text-center flex flex-col items-center gap-1.5">
              <h1 className="font-display text-sm font-semibold text-[#F2F4F7]">
                No active decision recorded yet
              </h1>
              <p className="text-xs text-[#F2F4F7]/50 max-w-md">
                Act on the Play tab (/) to stream game-state progression and
                Bayesian opponent range updates.
              </p>
            </div>
          ))}
      </div>
    </div>
  );
}

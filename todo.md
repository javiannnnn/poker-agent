# Feature Checklist: Poker Play UI & Action Win-Probability Analysis

## Throughput Checkpoint
- [x] Blocking first steps: `poker-types.ts`, `hand-matrix.ts`, `poker-engine.ts`, `session-sync.ts`, `game-context.tsx` before UI work.
- [ ] Independent workstreams: Play UI (`PlayingCard.tsx`, `TopNav.tsx`, `app/page.tsx`) and Analysis UI (`ActionWinMatrix.tsx`, `app/analysis/page.tsx`) in parallel after Step 2.
- [ ] Shared mutable state: `globals.css` and `layout.tsx` edited once in a single pass.
- [ ] Smallest safe decomposition: Direct implementation in `web/` with pure math + real build/server verification.

## Steps
- [ ] Step 1: Core Types & 13x13 Action Win-Probability Engine
- [ ] Step 2: Cross-Tab Session Sync & Context
- [ ] Step 3: Fluid Motion & Styling Foundation
- [ ] Step 4: Play 1v1 UI Redesign
- [ ] Step 5: Techy Analysis Console & 13x13 Action Win-Probability Matrix
- [ ] Step 6: Verification (tsc, lint, unit math check, next build, live route probes)

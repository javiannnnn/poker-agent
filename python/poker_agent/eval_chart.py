"""Pure-stdlib PNG chart generator for Telegram eval reports (no PIL/matplotlib needed).

Renders:
  1. render_eval_chart(name, results_text) -> PNG bytes
     Horizontal win/loss bar chart with 95% CI whiskers for snapshot evals.
  2. render_slumbot_chart(name, records) -> PNG bytes
     Cumulative BB win/loss curve + summary stats for Slumbot runs.
"""
from __future__ import annotations

import math
import re
import statistics
import struct
import zlib
from dataclasses import dataclass

# 5x7 uppercase/lowercase/digit/symbol bitmap font (5 bits wide, 7 rows tall).
_FONT_5X7: dict[str, tuple[int, ...]] = {
    " ": (0, 0, 0, 0, 0, 0, 0),
    "!": (4, 4, 4, 4, 4, 0, 4),
    "%": (25, 25, 2, 4, 8, 19, 19),
    "(": (2, 4, 8, 8, 8, 4, 2),
    ")": (8, 4, 2, 2, 2, 4, 8),
    "+": (0, 4, 4, 31, 4, 4, 0),
    ",": (0, 0, 0, 0, 4, 4, 8),
    "-": (0, 0, 0, 31, 0, 0, 0),
    "=": (0, 0, 31, 0, 31, 0, 0),
    ".": (0, 0, 0, 0, 0, 12, 12),
    "/": (1, 1, 2, 4, 8, 16, 16),
    ":": (0, 12, 12, 0, 12, 12, 0),
    "_": (0, 0, 0, 0, 0, 0, 31),
    "|": (4, 4, 4, 4, 4, 4, 4),
    "~": (0, 0, 10, 21, 0, 0, 0),
    "±": (0, 4, 14, 4, 0, 14, 0),
    "·": (0, 0, 0, 4, 0, 0, 0),
    "0": (14, 17, 19, 21, 25, 17, 14),
    "1": (4, 12, 4, 4, 4, 4, 14),
    "2": (14, 17, 1, 2, 4, 8, 31),
    "3": (30, 1, 1, 14, 1, 1, 30),
    "4": (2, 6, 10, 18, 31, 2, 2),
    "5": (31, 16, 30, 1, 1, 17, 14),
    "6": (6, 8, 16, 30, 17, 17, 14),
    "7": (31, 1, 2, 4, 8, 8, 8),
    "8": (14, 17, 17, 14, 17, 17, 14),
    "9": (14, 17, 17, 15, 1, 2, 12),
    "A": (14, 17, 17, 31, 17, 17, 17),
    "B": (30, 17, 17, 30, 17, 17, 30),
    "C": (14, 17, 16, 16, 16, 17, 14),
    "D": (28, 18, 17, 17, 17, 18, 28),
    "E": (31, 16, 16, 30, 16, 16, 31),
    "F": (31, 16, 16, 30, 16, 16, 16),
    "G": (14, 17, 16, 23, 17, 17, 15),
    "H": (17, 17, 17, 31, 17, 17, 17),
    "I": (14, 4, 4, 4, 4, 4, 14),
    "J": (7, 2, 2, 2, 2, 18, 12),
    "K": (17, 18, 20, 24, 20, 18, 17),
    "L": (16, 16, 16, 16, 16, 16, 31),
    "M": (17, 27, 21, 21, 17, 17, 17),
    "N": (17, 25, 21, 19, 17, 17, 17),
    "O": (14, 17, 17, 17, 17, 17, 14),
    "P": (30, 17, 17, 30, 16, 16, 16),
    "Q": (14, 17, 17, 17, 21, 18, 13),
    "R": (30, 17, 17, 30, 20, 18, 17),
    "S": (15, 16, 16, 14, 1, 1, 30),
    "T": (31, 4, 4, 4, 4, 4, 4),
    "U": (17, 17, 17, 17, 17, 17, 14),
    "V": (17, 17, 17, 17, 17, 10, 4),
    "W": (17, 17, 17, 21, 21, 27, 17),
    "X": (17, 17, 10, 4, 10, 17, 17),
    "Y": (17, 17, 10, 4, 4, 4, 4),
    "Z": (31, 1, 2, 4, 8, 16, 31),
    "a": (0, 0, 14, 1, 15, 17, 15),
    "b": (16, 16, 22, 25, 17, 17, 30),
    "c": (0, 0, 14, 16, 16, 17, 14),
    "d": (1, 1, 13, 19, 17, 17, 15),
    "e": (0, 0, 14, 17, 31, 16, 14),
    "f": (6, 9, 8, 28, 8, 8, 8),
    "g": (0, 15, 17, 17, 15, 1, 14),
    "h": (16, 16, 22, 25, 17, 17, 17),
    "i": (4, 0, 12, 4, 4, 4, 14),
    "j": (2, 0, 6, 2, 2, 18, 12),
    "k": (16, 16, 18, 20, 24, 20, 18),
    "l": (12, 4, 4, 4, 4, 4, 14),
    "m": (0, 0, 26, 21, 21, 17, 17),
    "n": (0, 0, 22, 25, 17, 17, 17),
    "o": (0, 0, 14, 17, 17, 17, 14),
    "p": (0, 0, 30, 17, 30, 16, 16),
    "q": (0, 0, 13, 19, 15, 1, 1),
    "r": (0, 0, 22, 25, 16, 16, 16),
    "s": (0, 0, 14, 16, 14, 1, 30),
    "t": (8, 8, 28, 8, 8, 9, 6),
    "u": (0, 0, 17, 17, 17, 19, 13),
    "v": (0, 0, 17, 17, 17, 10, 4),
    "w": (0, 0, 17, 17, 21, 21, 10),
    "x": (0, 0, 17, 10, 4, 10, 17),
    "y": (0, 0, 17, 17, 15, 1, 14),
    "z": (0, 0, 31, 2, 4, 8, 31),
}

# Dark high-contrast palette (RGB)
BG = (15, 23, 42)         # slate-900
PANEL = (30, 41, 59)      # slate-800
BORDER = (51, 65, 85)     # slate-700
GRID = (45, 58, 78)
FG = (241, 245, 249)      # slate-100
MUTED = (148, 163, 184)   # slate-400
GREEN = (34, 197, 94)     # emerald-500
GREEN_DIM = (22, 68, 52)
RED = (239, 68, 68)       # red-500
RED_DIM = (76, 30, 42)
AMBER = (245, 158, 11)
WHITE = (255, 255, 255)


class _Canvas:
    def __init__(self, w: int, h: int, bg: tuple[int, int, int] = BG):
        self.w, self.h = w, h
        self.buf = bytearray(bytes(bg) * (w * h))

    def px(self, x: int, y: int, c: tuple[int, int, int]) -> None:
        if 0 <= x < self.w and 0 <= y < self.h:
            i = (y * self.w + x) * 3
            self.buf[i] = c[0]
            self.buf[i + 1] = c[1]
            self.buf[i + 2] = c[2]

    def blend_px(self, x: int, y: int, c: tuple[int, int, int], alpha: float) -> None:
        if 0 <= x < self.w and 0 <= y < self.h:
            i = (y * self.w + x) * 3
            inv = 1.0 - alpha
            self.buf[i] = int(self.buf[i] * inv + c[0] * alpha)
            self.buf[i + 1] = int(self.buf[i + 1] * inv + c[1] * alpha)
            self.buf[i + 2] = int(self.buf[i + 2] * inv + c[2] * alpha)

    def rect(self, x0: int, y0: int, x1: int, y1: int, c: tuple[int, int, int]) -> None:
        x0, x1 = max(0, min(x0, x1)), min(self.w, max(x0, x1))
        y0, y1 = max(0, min(y0, y1)), min(self.h, max(y0, y1))
        if x0 >= x1 or y0 >= y1:
            return
        row = bytes(c) * (x1 - x0)
        for y in range(y0, y1):
            start = (y * self.w + x0) * 3
            self.buf[start:start + len(row)] = row

    def box_outline(self, x0: int, y0: int, x1: int, y1: int, c: tuple[int, int, int]) -> None:
        self.rect(x0, y0, x1, y0 + 1, c)
        self.rect(x0, y1 - 1, x1, y1, c)
        self.rect(x0, y0, x0 + 1, y1, c)
        self.rect(x1 - 1, y0, x1, y1, c)

    def hline_dashed(self, x0: int, x1: int, y: int, c: tuple[int, int, int], dash: int = 6) -> None:
        for x in range(max(0, x0), min(self.w, x1)):
            if ((x - x0) // dash) % 2 == 0:
                self.px(x, y, c)

    def line(self, x0: int, y0: int, x1: int, y1: int, c: tuple[int, int, int], thick: int = 1) -> None:
        dx, dy = abs(x1 - x0), abs(y1 - y0)
        sx = 1 if x0 < x1 else -1
        sy = 1 if y0 < y1 else -1
        err = dx - dy
        while True:
            if thick <= 1:
                self.px(x0, y0, c)
            else:
                self.rect(x0, y0, x0 + thick, y0 + thick, c)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 > -dy:
                err -= dy
                x0 += sx
            if e2 < dx:
                err += dx
                y0 += sy

    def text_width(self, s: str, scale: int = 2) -> int:
        return len(s) * 6 * scale - (scale if s else 0)

    def text(self, x: int, y: int, s: str, c: tuple[int, int, int] = FG, scale: int = 2,
             align: str = "left") -> None:
        if align == "right":
            x -= self.text_width(s, scale)
        elif align == "center":
            x -= self.text_width(s, scale) // 2
        cx = x
        for ch in s:
            glyph = _FONT_5X7.get(ch) or _FONT_5X7.get(ch.upper()) or _FONT_5X7[" "]
            for ry, bits in enumerate(glyph):
                for rx in range(5):
                    if bits & (16 >> rx):
                        self.rect(cx + rx * scale, y + ry * scale,
                                  cx + (rx + 1) * scale, y + (ry + 1) * scale, c)
            cx += 6 * scale

    def to_png(self) -> bytes:
        def chunk(tag: bytes, data: bytes) -> bytes:
            body = tag + data
            return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

        raw = bytearray()
        stride = self.w * 3
        for y in range(self.h):
            raw.append(0)  # filter type 0 (None)
            raw.extend(self.buf[y * stride:(y + 1) * stride])
        ihdr = struct.pack(">IIBBBBB", self.w, self.h, 8, 2, 0, 0, 0)
        return (b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", ihdr)
                + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
                + chunk(b"IEND", b""))


@dataclass(frozen=True)
class MatchRow:
    label: str
    bb_per_100: float
    ci95: float
    hands: int
    chips: int


_RESULT_RE = re.compile(
    r"(?:seed\s+(?P<seed>\d+):\s*)?"
    r"(?P<a>.+?)\s+vs\s+(?P<b>.+?):\s*"
    r"(?P<bb>[+-]?\d+(?:\.\d+)?)\s*(?:±|\+/-)\s*(?P<ci>\d+(?:\.\d+)?)\s*bb/100"
    r"\s+over\s+(?P<hands>\d+)\s+hands\s*\((?P<chips>[+-]?\d+)\s+chips\)"
)


def _clean_opponent(spec: str, seed: str | None) -> str:
    s = spec.strip()
    if s.startswith("blueprint:"):
        s = s[len("blueprint:"):].split("@", 1)[0].rstrip("/").rsplit("/", 1)[-1]
    elif s.startswith("search:"):
        s = s[len("search:"):].split("@", 1)[0].rstrip("/").rsplit("/", 1)[-1] + "-search"
    return f"{s} (s{seed})" if seed and s not in ("checkcall", "potbet", "equity") else s


def parse_eval_results(text: str) -> list[MatchRow]:
    rows = []
    for line in text.splitlines():
        m = _RESULT_RE.search(line.strip())
        if not m:
            continue
        rows.append(MatchRow(
            label=_clean_opponent(m.group("b"), m.group("seed")),
            bb_per_100=float(m.group("bb")),
            ci95=float(m.group("ci")),
            hands=int(m.group("hands")),
            chips=int(m.group("chips")),
        ))
    return rows


def _fmt_chips(chips: int) -> str:
    sign = "+" if chips >= 0 else "-"
    a = abs(chips)
    if a >= 1_000_000:
        return f"{sign}{a / 1_000_000:.2f}M"
    if a >= 1_000:
        return f"{sign}{a / 1_000:.1f}k"
    return f"{chips:+d}"


def _symlog(v: float) -> float:
    return math.copysign(math.sqrt(abs(v)), v)


def render_eval_chart(name: str, results_text: str) -> bytes:
    """Horizontal win/loss bar chart with 95% CI whiskers for a snapshot eval."""
    rows = parse_eval_results(results_text)
    w = 860
    row_h = 54
    top_h = 84
    foot_h = 44
    h = top_h + max(1, len(rows)) * row_h + foot_h
    c = _Canvas(w, h)

    # Header
    c.rect(0, 0, w, top_h - 8, PANEL)
    c.rect(0, top_h - 8, w, top_h - 7, BORDER)
    c.text(24, 18, f"EVAL: {name}", FG, scale=2)
    wins = sum(1 for r in rows if r.bb_per_100 - r.ci95 > 0)
    losses = sum(1 for r in rows if r.bb_per_100 + r.ci95 < 0)
    ties = len(rows) - wins - losses
    total_hands = sum(r.hands for r in rows)
    c.text(24, 46, f"{total_hands:,} hands · {len(rows)} matches", MUTED, scale=2)

    badge_txt = f"{wins}W  {losses}L" + (f"  {ties}T" if ties else "")
    badge_col = GREEN if losses == 0 and wins > 0 else (RED if losses > wins else AMBER)
    bw = c.text_width(badge_txt, 2) + 24
    c.rect(w - 24 - bw, 20, w - 24, 52, GREEN_DIM if badge_col == GREEN else (RED_DIM if badge_col == RED else PANEL))
    c.box_outline(w - 24 - bw, 20, w - 24, 52, badge_col)
    c.text(w - 24 - bw // 2, 29, badge_txt, badge_col, scale=2, align="center")

    if not rows:
        c.text(w // 2, top_h + 16, "No parsed match results", MUTED, scale=2, align="center")
        return c.to_png()

    # Plot bounds: left labels [24..235], bar area [245..615], right readouts [625..836]
    bar_l, bar_r = 245, 615
    max_abs = max(max(abs(r.bb_per_100) + r.ci95 for r in rows), 10.0)
    has_neg = any(r.bb_per_100 - r.ci95 < 0 for r in rows)
    zero_x = (bar_l + bar_r) // 2 if has_neg else bar_l + 28
    span = (bar_r - zero_x - 10) if not has_neg else min(zero_x - bar_l - 10, bar_r - zero_x - 10)
    max_s = _symlog(max_abs)

    def x_of(bb: float) -> int:
        return int(round(zero_x + (_symlog(bb) / max_s) * span))

    # Zero axis line
    c.rect(zero_x, top_h, zero_x + 2, top_h + len(rows) * row_h, BORDER)

    for idx, r in enumerate(rows):
        y0 = top_h + idx * row_h
        if idx % 2 == 1:
            c.rect(16, y0 + 2, w - 16, y0 + row_h - 2, (21, 31, 52))
        mid_y = y0 + row_h // 2

        # Opponent label
        lbl = r.label[:17]
        c.text(24, mid_y - 7, lbl, FG, scale=2)

        # Bar
        sig_win = r.bb_per_100 - r.ci95 > 0
        sig_loss = r.bb_per_100 + r.ci95 < 0
        bar_col = GREEN if r.bb_per_100 >= 0 else RED
        if not sig_win and not sig_loss:
            bar_col = AMBER
        bx = x_of(r.bb_per_100)
        c.rect(min(zero_x, bx), mid_y - 11, max(zero_x, bx), mid_y + 11, bar_col)

        # 95% CI whisker
        lo_x = max(bar_l, x_of(r.bb_per_100 - r.ci95))
        hi_x = min(bar_r, x_of(r.bb_per_100 + r.ci95))
        c.rect(lo_x, mid_y - 1, hi_x, mid_y + 2, WHITE)
        c.rect(lo_x, mid_y - 6, lo_x + 2, mid_y + 7, WHITE)
        c.rect(hi_x - 1, mid_y - 6, hi_x + 1, mid_y + 7, WHITE)

        # Readout
        score_str = f"{r.bb_per_100:+.1f} ± {r.ci95:.1f}"
        c.text(w - 24, mid_y - 14, score_str, bar_col, scale=2, align="right")
        c.text(w - 24, mid_y + 5, f"{_fmt_chips(r.chips)} chips", MUTED, scale=1, align="right")

    # Footer
    fy = h - foot_h + 14
    c.rect(0, h - foot_h, w, h - foot_h + 1, BORDER)
    c.text(zero_x, fy, "0", MUTED, scale=2, align="center")
    c.text(24, fy + 3, "bb/100 (sqrt scale · white = 95% CI)", MUTED, scale=1)
    c.text(w - 24, fy + 3, "GREEN=WIN  RED=LOSS  AMBER=NOISE", MUTED, scale=1, align="right")
    return c.to_png()


def render_slumbot_chart(name: str, records: list[dict], target: int | None = None) -> bytes:
    """Cumulative BB bankroll chart for a Slumbot evaluation run."""
    w, h = 860, 460
    c = _Canvas(w, h)

    wins = [r["winnings"] for r in records if r.get("winnings") is not None]
    errors = sum(1 for r in records if r.get("error"))
    n = len(wins)
    chips = sum(wins)
    bb100 = (chips / 100.0 / n * 100.0) if n else 0.0
    ci95 = (1.96 * statistics.stdev(x / 100.0 for x in wins) / math.sqrt(n) * 100.0) if n > 1 else 0.0

    # Header
    top_h = 84
    c.rect(0, 0, w, top_h - 8, PANEL)
    c.rect(0, top_h - 8, w, top_h - 7, BORDER)
    c.text(24, 18, f"SLUMBOT: {name}", FG, scale=2)
    prog = f"{n:,} / {target:,} hands" if target else f"{n:,} hands"
    c.text(24, 46, f"{prog} · {chips:+,} chips · {errors} err", MUTED, scale=2)

    col = GREEN if bb100 >= 0 else RED
    badge = f"{bb100:+.1f} ± {ci95:.1f} bb/100" if n > 1 else f"{bb100:+.1f} bb/100"
    bw = c.text_width(badge, 2) + 22
    c.rect(w - 24 - bw, 20, w - 24, 52, GREEN_DIM if col == GREEN else RED_DIM)
    c.box_outline(w - 24 - bw, 20, w - 24, 52, col)
    c.text(w - 24 - bw // 2, 29, badge, col, scale=2, align="center")

    # Plot area
    pl, pr, pt, pb = 84, w - 28, top_h + 18, h - 86
    c.rect(pl, pt, pr, pb, (20, 30, 48))
    c.box_outline(pl, pt, pr, pb, BORDER)

    if n < 2:
        c.text((pl + pr) // 2, (pt + pb) // 2 - 7, "Not enough hands yet", MUTED, scale=2, align="center")
        return c.to_png()

    # Cumulative BB series (downsampled to <= 400 points for fast drawing)
    cum = []
    acc = 0.0
    for x in wins:
        acc += x / 100.0
        cum.append(acc)
    step = max(1, len(cum) // 400)
    pts = [(i + 1, cum[i]) for i in range(0, len(cum), step)]
    if pts[-1][0] != n:
        pts.append((n, cum[-1]))

    ymin = min(0.0, min(v for _, v in pts))
    ymax = max(0.0, max(v for _, v in pts))
    pad = max((ymax - ymin) * 0.12, 25.0)
    ymin -= pad
    ymax += pad

    def px_x(hand_i: int) -> int:
        return pl + int(round((hand_i / n) * (pr - pl - 2))) + 1

    def px_y(bb_val: float) -> int:
        return pb - 1 - int(round(((bb_val - ymin) / (ymax - ymin)) * (pb - pt - 2)))

    # Horizontal grid + Y labels
    for frac in (0.0, 0.25, 0.5, 0.75, 1.0):
        val = ymin + frac * (ymax - ymin)
        gy = px_y(val)
        c.rect(pl + 1, gy, pr - 1, gy + 1, GRID)
        c.text(pl - 8, gy - 4, f"{val:+.0f}", MUTED, scale=1, align="right")

    # Zero line
    zy = px_y(0.0)
    c.hline_dashed(pl + 1, pr - 1, zy, MUTED, dash=6)

    # Shaded fill + curve
    prev_xy = (px_x(0), zy)
    for hi, val in pts:
        nx, ny = px_x(hi), px_y(val)
        # Subtle vertical fill to zero line
        fill_col = GREEN_DIM if val >= 0 else RED_DIM
        if nx > prev_xy[0]:
            for fx in range(prev_xy[0], nx + 1):
                c.rect(fx, min(ny, zy), fx + 1, max(ny, zy), fill_col)
        prev_xy = (nx, ny)

    # Redraw zero line on top of fill, then curve
    c.hline_dashed(pl + 1, pr - 1, zy, MUTED, dash=6)
    prev_xy = (px_x(0), zy)
    for hi, val in pts:
        nx, ny = px_x(hi), px_y(val)
        c.line(prev_xy[0], prev_xy[1], nx, ny, col, thick=2)
        prev_xy = (nx, ny)

    # X-axis labels
    c.text(pl, pb + 8, "0", MUTED, scale=1)
    c.text((pl + pr) // 2, pb + 8, f"{n // 2:,}", MUTED, scale=1, align="center")
    c.text(pr, pb + 8, f"{n:,} hands", MUTED, scale=1, align="right")

    # Footer stats strip
    fy = h - 46
    c.rect(0, h - 54, w, h - 53, BORDER)
    won_h = sum(1 for x in wins if x > 0)
    lost_h = sum(1 for x in wins if x < 0)
    ai_w = sum(1 for x in wins if x >= 19000)
    ai_l = sum(1 for x in wins if x <= -19000)
    std_bb = statistics.stdev(x / 100.0 for x in wins) if n > 1 else 0.0
    c.text(24, fy, f"Net: {cum[-1]:+.0f} BB  |  Hands W/L: {won_h:,}/{lost_h:,}  |  All-ins: {ai_w}W-{ai_l}L  |  Std: {std_bb:.1f} BB/h",
           MUTED, scale=1)
    return c.to_png()

import struct

from poker_agent.eval_chart import parse_eval_results, render_eval_chart, render_slumbot_chart

SAMPLE_RESULTS = """\
seed 1: blueprint:large2000-v1-2h@large2000@large vs blueprint:small-v1@small@small: +10.33 ± 5.68 bb/100 over 200000 hands (+2065187 chips)
seed 2: blueprint:large2000-v1-2h@large2000@large vs blueprint:small-v1@small@small: +4.97 ± 5.64 bb/100 over 200000 hands (+994940 chips)
seed 1: blueprint:large2000-v1-2h@large2000@large vs checkcall: +317.24 ± 29.50 bb/100 over 20000 hands (+6344852 chips)
seed 1: blueprint:large2000-v1-2h@large2000@large vs potbet: +495.80 ± 82.19 bb/100 over 20000 hands (+9916009 chips)
seed 1: blueprint:large2000-v1-2h@large2000@large vs equity: -12.40 ± 8.10 bb/100 over 20000 hands (-248000 chips)
"""


def _png_dims(data: bytes) -> tuple[int, int]:
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    assert data[12:16] == b"IHDR"
    return struct.unpack(">II", data[16:24])


def test_parse_eval_results():
    rows = parse_eval_results(SAMPLE_RESULTS)
    assert len(rows) == 5
    assert rows[0].label == "small-v1 (s1)"
    assert rows[0].bb_per_100 == 10.33
    assert rows[0].ci95 == 5.68
    assert rows[2].label == "checkcall"
    assert rows[4].bb_per_100 == -12.40


def test_render_eval_chart_valid_png():
    png = render_eval_chart("large2000-v1-2h", SAMPLE_RESULTS)
    w, h = _png_dims(png)
    assert w == 860 and h > 300


def test_render_slumbot_chart_valid_png():
    recs = [{"winnings": 200 if i % 3 else -350} for i in range(120)]
    png = render_slumbot_chart("large2000-v1-2h-search", recs, target=20_000)
    w, h = _png_dims(png)
    assert (w, h) == (860, 460)

"""Pure text renderer for the HHKB analog depth bar."""
from __future__ import annotations

ACT_PM = 350  # 1.4 mm of the 4.0 mm full scale
BLOCK = "\u2588"
PEAK_CHAR = "\u2592"
BAR_WIDTH = 5
RESET = "\x1b[0m"
BELOW_ACT = "\x1b[36m"
AT_ACT = "\x1b[92m"
BOLD = "\x1b[1m"


def clamp(value, low, high):
    return max(low, min(high, value))


def depth_percent(travel_pm):
    """Integer percent of the 0..1000 per-mille range."""
    return clamp(int(travel_pm), 0, 1000) // 10


def bar_rows(travel_pm, height):
    """Number of filled rows for a bar of the given interior height."""
    return int(round(depth_percent(travel_pm) * height / 100.0))


def decay_peak(peak_pm, travel_pm, step=20):
    """Peak hold that falls by at most two percent per redraw."""
    return clamp(max(int(travel_pm), int(peak_pm) - step), 0, 1000)


def _field(state, name, default=0):
    if isinstance(state, dict):
        return state.get(name, default)
    return getattr(state, name, default)


def render_to_string(state, height=24):
    """Render one frame; ANSI colour is reset at the end of every line."""
    label = str(_field(state, "label", "-"))
    travel = clamp(int(_field(state, "travel_pm", 0)), 0, 1000)
    act = clamp(int(_field(state, "act_pm", ACT_PM)), 0, 1000)
    peak = clamp(int(_field(state, "peak_pm", travel)), 0, 1000)
    height = max(4, int(height))

    pct = depth_percent(travel)
    peak_pct = depth_percent(peak)
    filled = bar_rows(travel, height)
    peak_row = bar_rows(peak, height)
    act_row = bar_rows(act, height)
    colour = AT_ACT if travel >= act else BELOW_ACT

    side = [
        f"Key: {label}",
        f"Depth: {pct}%",
        f"Travel: {travel / 250.0:.2f} mm",
        f"Actuation: {act / 250.0:.2f} mm",
        f"Peak: {peak_pct}%",
    ]
    inner = 42
    lines = [f"{BOLD}HHKB analog depth viewer{RESET}"]
    lines.append("\u250c" + "\u2500" * BAR_WIDTH + "\u252c" + "\u2500" * inner + "\u2510" + RESET)

    for i in range(height):
        from_bottom = height - i
        cell = " " * BAR_WIDTH
        if from_bottom <= filled:
            cell = BLOCK * BAR_WIDTH
        elif from_bottom == peak_row and peak_row > filled:
            cell = PEAK_CHAR + " " * (BAR_WIDTH - 1)
        bar_right = "\u2502"
        if from_bottom == act_row:
            bar_right = "\u25b8"
        text = side[i] if i < len(side) else ""
        if from_bottom == act_row and i >= len(side):
            text = "actuation"
        lines.append(
            f"\u2502{colour}{cell}{RESET}{bar_right} "
            + text.ljust(inner - 1)
            + "\u2502"
            + RESET
        )
    lines.append("\u2514" + "\u2500" * BAR_WIDTH + "\u2534" + "\u2500" * inner + "\u2518" + RESET)
    return "\n".join(lines) + "\n"

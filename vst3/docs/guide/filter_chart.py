"""The Low cut / High cut chart of the user guide (images/filters-en.svg, images/filters-ru.svg, images/filters-ja.svg).

The laws come from the engine (src/ud_scales.h: LowCutToHz, HighCutToHz, CutTangent; src/ud_engine.h: the
one-pole filters and the shelf that comes with the high cut). Run with Python 3, numpy, scipy and matplotlib:
    python filter_chart.py
The Japanese chart requires Noto Sans JP. Its glyphs are stored as paths in the SVG.
"""
import math
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.ticker import FixedFormatter, FixedLocator, NullLocator
from scipy.optimize import brentq

ORIGINAL_RATE = 44100.0
TEAL, TEAL_LIGHT = "#2a8f86", "#8fcfc8"
CORAL, CORAL_LIGHT, CORAL_DARK = "#e8664a", "#f3b3a3", "#c4432a"
INK, SOFT, RULE = "#24222c", "#5d5968", "#e3e0ea"


def low_cut_law(v):
    return 20.0 * math.exp(v / 10 * math.log(1000.0 / 20.0))


def high_cut_law(v):
    return 20000.0 * math.exp(v / 10 * math.log(1000.0 / 20000.0))


def actual_minus_3db(f):
    return 44100.0 / math.pi * math.atan(math.pi * f / 44100.0)


def tangent(hz, rate=ORIGINAL_RATE):
    angle = ORIGINAL_RATE / rate * math.atan(math.pi * hz / ORIGINAL_RATE)
    return math.tan(min(angle, 0.45 * math.pi))


def low_pass(freqs, hz, rate=ORIGINAL_RATE):
    t = tangent(hz, rate)
    w = np.tan(np.pi * freqs / rate)
    return 1.0 / (1.0 + 1j * w / t)


def high_cut_response(freqs, knob, rate=ORIGINAL_RATE):
    lp = low_pass(freqs, high_cut_law(knob), rate)
    pole, zero = tangent(3535.534, rate), tangent(5000.0, rate)
    shelf_lp = low_pass(freqs, 3535.534, rate)
    shelf = shelf_lp + (pole / zero) * (1.0 - shelf_lp)
    return lp * shelf


def low_cut_response(freqs, knob, rate=ORIGINAL_RATE):
    return 1.0 - low_pass(freqs, low_cut_law(knob), rate)


def shelf_response(freqs, rate=ORIGINAL_RATE):
    pole, zero = tangent(3535.534, rate), tangent(5000.0, rate)
    shelf_lp = low_pass(freqs, 3535.534, rate)
    return shelf_lp + (pole / zero) * (1.0 - shelf_lp)


def total_minus_3db(knob):
    return brentq(lambda f: float(db(high_cut_response(np.array([f]), knob))[0]) + 3.0, 100.0, 21000.0)


def db(h):
    return 20.0 * np.log10(np.abs(h))


def filter_chart(lang, path):
    words = {
        "en": {
            "left_title": "Where the filters cut (−3 dB)",
            "right_title": "Response at 44.1 kHz",
            "knob": "Low cut / High cut value",
            "cutoff": "Frequency of the −3 dB point",
            "freq": "Frequency",
            "gain": "Level, dB",
            "low": "Low cut",
            "heard": "High cut as heard",
            "filter": "High cut filter alone",
            "law": "High cut scale",
            "at_min": "at 0.1: law 19.4 kHz, filter 13.3 kHz,\nas heard 7.2 kHz",
            "meet": "about 1 kHz at 10",
            "minus3": "−3 dB = cutoff",
            "shelf": "shelf alone: comes with\nHigh cut at any value",
            "hz": "Hz", "khz": "kHz", "comma": False,
        },
        "ru": {
            "left_title": "Где режут фильтры (−3 дБ)",
            "right_title": "АЧХ при 44,1 кГц",
            "knob": "Значение Low cut / High cut",
            "cutoff": "Частота точки −3 дБ",
            "freq": "Частота",
            "gain": "Уровень, дБ",
            "low": "Low cut",
            "heard": "High cut на слух",
            "filter": "High cut, только фильтр",
            "law": "High cut, закон ручки",
            "at_min": "при 0,1: по закону 19,4 кГц, фильтр 13,3 кГц,\nна слух 7,2 кГц",
            "meet": "около 1 кГц при 10",
            "minus3": "−3 дБ = частота среза",
            "shelf": "только полка: включается\nс High cut при любом значении",
            "hz": "Гц", "khz": "кГц", "comma": True,
        },
        "ja": {
            "left_title": "カットオフ周波数（−3 dB）",
            "right_title": "周波数特性（44.1 kHz）",
            "knob": "Low cut / High cut の設定値",
            "cutoff": "−3 dB となる周波数",
            "freq": "周波数",
            "gain": "レベル（dB）",
            "low": "Low cut",
            "heard": "High cut（合成）",
            "filter": "High cut（フィルター単体）",
            "law": "High cut（目盛り）",
            "at_min": "0.1：目盛り 19.4 kHz、単体 13.3 kHz、\n合成 7.2 kHz",
            "meet": "10 で約 1 kHz",
            "minus3": "−3 dB：カットオフ",
            "shelf": "固定シェルフのみ\nHigh cut 時に常に有効",
            "hz": "Hz", "khz": "kHz", "comma": False,
        },
    }[lang]

    plt.rcParams.update({
        "font.family": "Noto Sans JP" if lang == "ja" else "Segoe UI",
        "font.size": 7.6,
        "svg.fonttype": "path" if lang == "ja" else "none",
        "axes.edgecolor": "#b9b3c6",
        "axes.labelcolor": SOFT,
        "xtick.color": SOFT,
        "ytick.color": SOFT,
        "axes.linewidth": 0.7,
    })
    figure, (left, right) = plt.subplots(1, 2, figsize=(7.0, 3.0), gridspec_kw={"wspace": 0.32})

    def freq_label(value):
        if value >= 1000:
            number, unit = f"{value / 1000:g}", words["khz"]
        else:
            number, unit = f"{value:g}", words["hz"]
        if words["comma"]:
            number = number.replace(".", ",")
        return f"{number} {unit}"

    ticks = [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]
    tick_labels = [freq_label(v) for v in ticks]
    box = {"boxstyle": "round,pad=0.2", "facecolor": "white", "edgecolor": "none", "alpha": 0.9}

    # Left: the -3 dB point against the knob.
    knobs = np.linspace(0.1, 10.0, 300)
    low = np.array([low_cut_law(k) for k in knobs])
    law = np.array([high_cut_law(k) for k in knobs])
    alone = np.array([actual_minus_3db(f) for f in law])
    heard = np.array([total_minus_3db(k) for k in knobs])
    left.plot(knobs, law, color=CORAL_LIGHT, lw=1.2, ls=(0, (4, 2.5)), label=words["law"])
    left.plot(knobs, alone, color=CORAL, lw=1.1, label=words["filter"])
    left.plot(knobs, heard, color=CORAL_DARK, lw=2.1, label=words["heard"])
    left.plot(knobs, low, color=TEAL, lw=2.1, label=words["low"])
    left.scatter([0.1, 0.1, 0.1], [law[0], alone[0], heard[0]], s=10, color=[CORAL_LIGHT, CORAL, CORAL_DARK], zorder=5)
    left.set_yscale("log")
    left.set_ylim(15, 60000)
    left.set_xlim(-0.1, 10.3)
    left.yaxis.set_major_locator(FixedLocator(ticks))
    left.yaxis.set_major_formatter(FixedFormatter(tick_labels))
    left.yaxis.set_minor_locator(NullLocator())
    left.set_xticks(range(0, 11))
    left.grid(True, color=RULE, lw=0.6)
    left.set_axisbelow(True)
    left.set_xlabel(words["knob"])
    left.set_ylabel(words["cutoff"])
    left.set_title(words["left_title"], color=INK, fontsize=9, fontweight="semibold", loc="left")
    left.text(0.35, 36000, words["at_min"], color=CORAL_DARK, fontsize=6.8, va="center", bbox=box)
    left.annotate(words["meet"], xy=(10, 980), xytext=(9.9, 3000), color=INK, fontsize=6.8, ha="right",
                  arrowprops={"arrowstyle": "-", "color": SOFT, "lw": 0.6}, bbox=box)
    left.scatter([10], [980], s=12, color=INK, zorder=6)
    left.legend(loc="center left", bbox_to_anchor=(0.0, 0.42), fontsize=6.6, frameon=False)
    for side in ("top", "right"):
        left.spines[side].set_visible(False)

    # Right: the responses as heard, the shelf alone, and the -3 dB line.
    freqs = np.geomspace(15, 20000, 600)
    right.axhline(-3, color=INK, lw=0.8, ls=(0, (3, 2)), zorder=1)
    settings = (1, 5, 10)
    lows = (TEAL_LIGHT, "#55aea5", TEAL)
    highs = (CORAL_LIGHT, CORAL, CORAL_DARK)
    for knob, low_colour, high_colour in zip(settings, lows, highs):
        right.plot(freqs, db(low_cut_response(freqs, knob)), color=low_colour, lw=1.5, zorder=3)
        right.plot(freqs, db(high_cut_response(freqs, knob)), color=high_colour, lw=1.5, zorder=3)
        cut_low = low_cut_law(knob)
        cut_high = total_minus_3db(knob)
        right.scatter([cut_low, cut_high], [-3, -3], s=10, color=[low_colour, high_colour], zorder=5)
        label = f"{knob:g}"
        if knob == 10:
            right.text(980, -3.6, "10", color=INK, fontsize=6.8, ha="center", va="top")
        else:
            right.text(cut_low * 1.12, -3.6, label, color=low_colour, fontsize=6.8, ha="left", va="top")
            right.text(cut_high * 1.1, -2.45, label, color=high_colour, fontsize=6.8, ha="left", va="bottom")
    right.plot(freqs, db(shelf_response(freqs)), color=CORAL, lw=1.0, ls=(0, (1, 1.6)), zorder=2)
    right.annotate(words["shelf"], xy=(14000, float(db(shelf_response(np.array([14000.0])))[0])),
                   xytext=(1700, -9.6), color=CORAL_DARK, fontsize=6.6, bbox=box,
                   arrowprops={"arrowstyle": "->", "color": CORAL, "lw": 0.7})
    right.text(17, -1.3, words["minus3"], color=INK, fontsize=6.8, bbox=box, zorder=6)
    right.set_xscale("log")
    right.set_xlim(15, 20000)
    right.set_ylim(-15, 1.5)
    right.xaxis.set_major_locator(FixedLocator(ticks))
    right.xaxis.set_major_formatter(FixedFormatter([label if v in (20, 100, 1000, 10000) else "" for v, label in zip(ticks, tick_labels)]))
    right.xaxis.set_minor_locator(NullLocator())
    right.set_yticks([0, -3, -6, -9, -12, -15])
    right.yaxis.set_major_formatter(FixedFormatter(["0", "−3", "−6", "−9", "−12", "−15"]))
    right.grid(True, color=RULE, lw=0.6)
    right.set_axisbelow(True)
    right.set_xlabel(words["freq"])
    right.set_ylabel(words["gain"])
    right.set_title(words["right_title"], color=INK, fontsize=9, fontweight="semibold", loc="left")
    for side in ("top", "right"):
        right.spines[side].set_visible(False)

    figure.savefig(path, format=Path(path).suffix[1:], bbox_inches="tight", pad_inches=0.04, dpi=200)
    plt.close(figure)


if __name__ == "__main__":
    images = Path(__file__).resolve().parent / "images"
    for language in ("en", "ru", "ja"):
        filter_chart(language, images / f"filters-{language}.svg")

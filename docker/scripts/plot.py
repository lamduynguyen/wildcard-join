#!/usr/bin/env python3
"""plot.py OUT_DIR: draw the figures from OUT_DIR/results.csv.

  figures/main.pdf   the five benchmark queries, median time per engine
  figures/sweep.pdf  filter2 and join2 against the number of patterns

PNG copies (300 dpi) are written next to the PDFs. Only needs matplotlib, so
it also runs outside the container:  python3 plot.py out/
"""
import csv, os, re, sys

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import FixedLocator, FuncFormatter, NullFormatter
except ImportError:
    sys.exit("plot.py needs matplotlib (pip install matplotlib)")

OUT = sys.argv[1]
FIG = os.path.join(OUT, "figures")

# One colour and one marker per engine, fixed, so every figure reads the same
# and the figures survive grayscale printing. Colours: the first three slots
# of a palette checked for colour-blind separation.
STYLE = {
    "umbraOurs":  dict(color="#257de0", marker="o", label="Umbra + ours"),
    "umbraNaive": dict(color="#f47230", marker="s", label="Umbra naive"),
    "duckdb":     dict(color="#00b894", marker="^", label="DuckDB"),
}
ORDER = ["umbraOurs", "umbraNaive", "duckdb"]
INK, INK2, GRID = "#191919", "#666666", "#e3e3e3"

plt.rcParams.update({
    "font.size": 8, "axes.labelsize": 8, "xtick.labelsize": 7, "ytick.labelsize": 7,
    "legend.fontsize": 7, "text.color": INK, "axes.labelcolor": INK,
    "xtick.color": INK2, "ytick.color": INK2, "axes.edgecolor": GRID,
    "axes.linewidth": 0.8, "xtick.major.size": 0, "ytick.major.size": 0,
    "xtick.minor.size": 0, "ytick.minor.size": 0,
    "axes.spines.top": False, "axes.spines.right": False,
    "pdf.fonttype": 42, "ps.fonttype": 42, "savefig.bbox": "tight", "savefig.pad_inches": 0.02,
})

def load():
    med = {}
    with open(os.path.join(OUT, "results.csv"), newline="") as f:
        for r in csv.DictReader(f):
            if r["median_s"]:
                med[(r["query"], r["engine"])] = float(r["median_s"])
    return med

def seconds(t, _=None):
    if t >= 1:
        return f"{t:g}"
    return f"{t:.2g}".lstrip("0") if t >= 0.01 else f"{t:.0e}"

def log_axis(axis, lo, hi):
    ticks = [m * 10 ** k for k in range(-3, 5) for m in (1,)]
    ticks = [t for t in ticks if lo / 1.5 <= t <= hi * 1.5]
    axis.set_major_locator(FixedLocator(ticks))
    axis.set_major_formatter(FuncFormatter(seconds))
    axis.set_minor_formatter(NullFormatter())

def save(fig, name):
    os.makedirs(FIG, exist_ok=True)
    fig.savefig(os.path.join(FIG, name + ".pdf"))
    fig.savefig(os.path.join(FIG, name + ".png"), dpi=300)
    plt.close(fig)
    print(f"wrote figures/{name}.pdf and .png")

def legend(fig, engines, y=1.0):
    handles = [plt.Line2D([], [], color=STYLE[e]["color"], marker=STYLE[e]["marker"],
                          markersize=5, linewidth=1.5, markeredgecolor="white",
                          markeredgewidth=0.8, label=STYLE[e]["label"]) for e in engines]
    fig.legend(handles=handles, loc="lower center", bbox_to_anchor=(0.5, y),
               ncol=len(handles), frameon=False, handlelength=1.8, columnspacing=1.4)

def main_figure(med):
    queries = [q for q in ["filter1", "filter2", "join1", "join2", "join3"]
               if any((q, e) in med for e in ORDER)]
    engines = [e for e in ORDER if any((q, e) in med for q in queries)]
    if not queries:
        return
    vals = [med[(q, e)] for q in queries for e in engines if (q, e) in med]
    fig, ax = plt.subplots(figsize=(3.4, 0.42 * len(queries) + 0.55))
    for i, q in enumerate(queries):
        y = len(queries) - 1 - i
        pts = [med[(q, e)] for e in engines if (q, e) in med]
        ax.plot([min(pts), max(pts)], [y, y], color=GRID, linewidth=2.5,
                solid_capstyle="round", zorder=1)
        for e in engines:
            if (q, e) in med:
                ax.plot(med[(q, e)], y, linestyle="none", markersize=6.5,
                        markeredgecolor="white", markeredgewidth=1.0, zorder=3,
                        marker=STYLE[e]["marker"], color=STYLE[e]["color"])
        # One label per row: how much faster ours is than Umbra without it,
        # which isolates the paper's technique (same engine otherwise).
        if (q, "umbraOurs") in med and (q, "umbraNaive") in med:
            s = med[(q, "umbraNaive")] / med[(q, "umbraOurs")]
            ax.annotate(f"{s:.0f}x" if s >= 10 else f"{s:.1f}x",
                        xy=(1.0, y), xycoords=("axes fraction", "data"),
                        xytext=(4, 0), textcoords="offset points",
                        va="center", ha="left", fontsize=7, color=INK2)
    ax.set_yticks(range(len(queries)))
    ax.set_yticklabels(list(reversed(queries)), color=INK)
    ax.set_ylim(-0.6, len(queries) - 0.4)
    ax.set_xscale("log")
    lo, hi = min(vals), max(vals)
    ax.set_xlim(lo / 1.6, hi * 1.6)
    log_axis(ax.xaxis, lo, hi)
    ax.grid(axis="x", color=GRID, linewidth=0.6)
    ax.set_axisbelow(True)
    ax.spines["left"].set_visible(False)
    ax.set_xlabel("query time, seconds (log scale, lower is better)")
    ax.annotate("faster than\nUmbra naive", xy=(1.0, len(queries) - 0.4),
                xycoords=("axes fraction", "data"), xytext=(4, 2), textcoords="offset points",
                va="bottom", ha="left", fontsize=6, color=INK2)
    legend(fig, engines, y=0.98)
    save(fig, "main")

def sweep_figure(med):
    series = {}
    for (q, e), t in med.items():
        m = re.fullmatch(r"(.+)_p(\d+)", q)
        if m:
            series.setdefault(m.group(1), {}).setdefault(e, []).append((int(m.group(2)), t))
    if not series:
        return
    names = sorted(series)
    engines = [e for e in ORDER if any(e in series[n] for n in names)]
    fig, axes = plt.subplots(1, len(names), figsize=(3.4 * len(names), 2.1), squeeze=False)
    for ax, n in zip(axes[0], names):
        allv, allx = [], []
        for e in engines:
            pts = sorted(series[n].get(e, []))
            if not pts:
                continue
            xs, ys = zip(*pts)
            allv += ys; allx += xs
            ax.plot(xs, ys, color=STYLE[e]["color"], linewidth=1.5, solid_joinstyle="round",
                    solid_capstyle="round", marker=STYLE[e]["marker"], markersize=5,
                    markeredgecolor="white", markeredgewidth=0.8, zorder=3)
        ax.set_xscale("log", base=2)
        xt = sorted(set(allx))
        ax.xaxis.set_major_locator(FixedLocator(xt))
        ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
        ax.xaxis.set_minor_formatter(NullFormatter())
        ax.set_yscale("log")
        lo, hi = min(allv), max(allv)
        ax.set_ylim(lo / 1.6, hi * 1.6)
        log_axis(ax.yaxis, lo, hi)
        ax.grid(axis="y", color=GRID, linewidth=0.6)
        ax.set_axisbelow(True)
        ax.set_title(n, fontsize=8, color=INK, loc="left")
        ax.set_xlabel("number of patterns")
    axes[0][0].set_ylabel("seconds (log scale)")
    legend(fig, engines, y=0.99)
    fig.tight_layout()
    save(fig, "sweep")

if __name__ == "__main__":
    med = load()
    main_figure(med)
    sweep_figure(med)

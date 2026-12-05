"""Summarize the same-runner dialogue editing benchmarks."""
import csv
from pathlib import Path
from statistics import median
import sys


def rows(path):
    with path.open(newline="") as stream:
        return {(row["height"], row["workload"]): row for row in csv.DictReader(stream)}


def build_report(directory):
    build_variants = [
        ("upstream", "legacy", "Upstream 0.17.5"),
        ("baseline", "legacy", "Original legacy"),
        ("baseline", "rgba", "Original RGBA"),
        ("optimized", "legacy", "Optimized legacy"),
        ("optimized", "rgba", "Optimized RGBA"),
        ("baseline", "auto", "Original auto"),
        ("optimized", "auto", "Optimized auto"),
        ("baseline-debug", "rgba", "Original debugoptimized RGBA"),
        ("baseline-release-assert", "rgba", "Original release with assertions RGBA"),
    ]
    data = {}
    for revision, api, label in build_variants:
        prefix = directory / f"{revision}.{api}"
        runs = [rows(Path(f"{prefix}.{n}.csv")) for n in range(1, 4)]
        alloc = rows(Path(f"{prefix}.alloc.csv"))
        data[label] = {
            case: {
                **{key: median(float(run[case][key]) for run in runs)
                   for key in runs[0][case] if key.endswith("_us") or key.startswith("cpu_")},
                **{key: float(alloc[case][key]) for key in ("allocations", "bytes")},
            }
            for case in runs[0]
        }

    lines = [
        "# Dialogue editing latency",
        "",
        "Milliseconds per render call. Each value is the median of three runs of 600 "
        "samples after 60 warm-up calls. Allocation requests and requested bytes are "
        "per render call from a separate static libass run. Dynamic dependency "
        "allocations are excluded. Composition is measured separately on initialized BGRA memory.",
    ]
    scalar = rows(directory / "optimized.rgba.scalar-reference.csv")
    lines += [
        "", "## BGRA composition at 1080p", "",
        "| Workload | Original native ms | Optimized native ms | Scalar source-over reference ms |",
        "|---|---:|---:|---:|",
    ]
    for workload in ("english", "typing", "burmese+japanese"):
        case = ("1080", workload)
        original = data["Original RGBA"][case]["composition_median_us"] / 1000
        optimized = data["Optimized RGBA"][case]["composition_median_us"] / 1000
        reference = float(scalar[case]["composition_median_us"]) / 1000
        lines.append(f"| {workload} | {original:.4f} | {optimized:.4f} | {reference:.4f} |")
    lines.extend(["", "The scalar reference composites clipped ordinary tiles without API preflight."])
    for case, upstream in data["Upstream 0.17.5"].items():
        lines += [
            "", f"## {case[1]} at {case[0]}p", "",
            "| Build/API | Median | P95 | P99 | CPU median | Compose median | "
            "Upstream ratio | Saved ms | Saved % | Allocations | Bytes | Allocations saved | Bytes saved |",
            "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
        ]
        for _, api, label in build_variants:
            sample = data[label][case]
            reference = None
            if label.startswith("Optimized") or label == "Original release with assertions RGBA":
                reference = data[f"Original {api.upper() if api == 'rgba' else api}"][case]
            if label == "Original RGBA":
                reference = data["Original debugoptimized RGBA"][case]
            keys = ("median_us", "p95_us", "p99_us", "cpu_median", "composition_median_us")
            latency = " | ".join(f"{sample[key] / 1000:.4f}" for key in keys)
            ratio = sample["median_us"] / upstream["median_us"]
            saved = " | — | —"
            alloc_saved = " | — | —"
            if reference is not None:
                delta = reference["median_us"] - sample["median_us"]
                saved = f" | {delta / 1000:.4f} | {100 * delta / reference['median_us']:.1f}%"
                alloc_saved = (f" | {reference['allocations'] - sample['allocations']:.2f}"
                               f" | {reference['bytes'] - sample['bytes']:.0f}")
            lines.append(f"| {label} | {latency} | {ratio:.2f}×{saved} | "
                         f"{sample['allocations']:.2f} | {sample['bytes']:.0f}{alloc_saved} |")
    (directory / "report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    build_report(Path(sys.argv[1]))

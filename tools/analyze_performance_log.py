#!/usr/bin/env python3
"""Summarize DXVK/Vulkan/PAK/cache diagnostics from one or more runtime logs.

This is an offline, read-only analyzer. It never modifies logs or game data.
"""
from pathlib import Path
import argparse
import re
import statistics
import sys

def values(pattern, text, cast=float):
    return [cast(x) for x in re.findall(pattern, text)]

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("logs", nargs="+", type=Path, help="runtime log files")
    args = ap.parse_args()
    chunks = []
    for path in args.logs:
        if not path.is_file():
            print(f"ERROR: log not found: {path}", file=sys.stderr)
            return 2
        chunks.append((path, path.read_text(errors="replace")))
    for path, data in chunks:
        print(f"\n=== {path} ===")
        backend = re.findall(r"(?:backend=|DXVK[- ]backend[:= ]+)(1\.9\.2|2\.6\.9)", data, re.I)
        print("Backend:", backend[-1] if backend else "not identified")

        gpu_avg = values(r"\[gpu-timestamp\].*?execution_ms avg=([0-9.]+)", data)
        gpu_max = values(r"\[gpu-timestamp\].*?max=([0-9.]+)", data)
        if gpu_avg:
            print(f"GPU timestamp windows: {len(gpu_avg)}; mean window avg={statistics.mean(gpu_avg):.3f} ms; "
                  f"worst reported max={max(gpu_max) if gpu_max else 'n/a'} ms")
            print("60 FPS budget: 16.667 ms; windows above budget:",
                  sum(x > 16.667 for x in gpu_avg))
        else:
            print("GPU timestamps: no samples (check HP_GPU_TIMESTAMPS wiring and profiler support)")

        wsi = re.findall(
            r"\[wsi-trace\]\s+(\w+)\s+150 calls avg=([0-9.]+)ms max=([0-9.]+)ms"
            r".*?p50_bucket=(\d+) p95_bucket=(\d+)", data)
        if wsi:
            for stage, avg, mx, p50, p95 in wsi:
                print(f"WSI {stage}: avg={avg} ms max={mx} ms p50_bucket={p50} p95_bucket={p95}")
        else:
            print("WSI trace: no aggregates (check HP_WSI_TRACE wiring and enable the launcher option)")

        queue = re.findall(
            r"\[queue-timing\] stage=([^ ]+) calls=(\d+) avg_ms=([0-9.]+) "
            r"max_ms=([0-9.]+) ge1ms=(\d+) ge4ms=(\d+) ge16ms=(\d+)", data)
        for stage, count, avg, mx, ge1, ge4, ge16 in queue:
            print(f"Queue {stage}: n={count} avg={avg} ms max={mx} ms >=1/4/16ms={ge1}/{ge4}/{ge16}")

        oom = len(re.findall(r"Memory allocation failed|VK_ERROR_OUT_OF_DEVICE_MEMORY|FatalAppExitW", data, re.I))
        print(f"Memory/OOM fatal markers: {oom}")
        budgets = re.findall(
            r"\[dxvk-memory-budget\] heap=(\d+) static=(\d+) MiB driverBudget=(\d+) MiB "
            r"driverUsage=(\d+) MiB internal=(\d+) MiB reserve=(\d+) MiB effective=(\d+) MiB", data)
        for heap, static, driver, usage, internal, reserve, effective in budgets:
            print(f"DXVK 1.9.2 live budget heap={heap}: previous={static} MiB driver_budget={driver} MiB "
                  f"driver_usage={usage} MiB internal={internal} MiB reserve={reserve} MiB effective={effective} MiB")
        for line in data.splitlines():
            if "Heap Size (MiB)" in line or re.search(r"^\s*\d+:\s+\d+\s+\d+\s+\d+", line):
                print("Memory:", line.strip())

        loaded = values(r"(?:VkPipelineCache loaded bytes=|pipeline cache file read bytes=)(\d+)", data, int)
        saved = values(r"(?:VkPipelineCache saved bytes=|pipeline cache saved bytes=)(\d+)", data, int)
        print(f"Pipeline cache: loaded={sum(loaded)} bytes across {len(loaded)} load event(s); "
              f"saved={sum(saved)} bytes across {len(saved)} save event(s)")
        if not loaded and not saved:
            print("Pipeline cache: no load/save evidence in this log")

        pak_skip = re.findall(r"pak-disk-cache skipped[^\n]*", data, re.I)
        pak_redirect = re.findall(r"(?:pak.*(?:redirect|cache hit)|(?:redirect|cache hit).*pak)[^\n]*", data, re.I)
        disk_stats = re.findall(r"\[pak-disk-cache\] redirect-stats lookups=(\d+) redirects=(\d+) misses=(\d+)", data)
        ram_stats = re.findall(r"\[pak-cache\] reads=(\d+) hits=(\d+) misses=(\d+) admissions=(\d+) evictions=(\d+) invalidations=(\d+) resident=(\d+) KiB limit=(\d+) MiB", data)
        if disk_stats:
            lookups, redirects, misses = map(int, disk_stats[-1])
            rate = (100.0 * redirects / lookups) if lookups else 0.0
            print(f"PAK disk redirects: lookups={lookups}, redirected={redirects}, misses={misses}, redirect_rate={rate:.1f}%")
        if ram_stats:
            reads, hits, misses, admissions, evictions, invalidations, resident, limit = map(int, ram_stats[-1])
            rate = (100.0 * hits / reads) if reads else 0.0
            print(f"PAK RAM cache: reads={reads}, hits={hits}, misses={misses}, hit_rate={rate:.1f}%, "
                  f"admissions={admissions}, evictions={evictions}, invalidations={invalidations}, "
                  f"resident={resident} KiB / {limit} MiB")
        prefetch = values(r"\[pak-prefetch\] completed=(\d+)", data, int)
        if prefetch:
            print(f"PAK prefetch completed: {max(prefetch)} requests (not equivalent to cache redirects)")
        print(f"PAK disk cache: skip markers={len(pak_skip)}, redirect log lines={len(pak_redirect)}")
        for line in pak_skip[:3] + pak_redirect[:5]:
            print("PAK:", line.strip())

        underruns = values(r"(?:underruns|xruns)=([0-9]+)", data, int)
        if underruns:
            print("Audio underrun/xrun counters found:", ", ".join(map(str, underruns[-8:])))
        else:
            print("Audio: no underrun/xrun counters found")

        issues = []
        if oom:
            issues.append("memory allocation/device-memory failure markers are present")
        if gpu_avg and statistics.mean(gpu_avg) > 16.667:
            issues.append("GPU execution windows exceed the 60 FPS frame budget")
        acquire_avg = [float(avg) for stage, avg, mx, p50, p95 in wsi if stage == "acquire"]
        if acquire_avg and statistics.mean(acquire_avg) > 8.0 and (not gpu_avg or statistics.mean(gpu_avg) <= 16.667):
            issues.append("Acquire wait is high while GPU timestamp averages are within budget; investigate compositor/WSI pacing")
        submit_avg = [float(avg) for stage, count, avg, mx, ge1, ge4, ge16 in queue if stage == "vk-queue-submit"]
        if submit_avg and statistics.mean(submit_avg) > 1.0:
            issues.append("CPU/driver queue submission overhead is elevated")
        backpressure_avg = [float(avg) for stage, count, avg, mx, ge1, ge4, ge16 in queue if stage == "queue-backpressure"]
        if backpressure_avg and statistics.mean(backpressure_avg) > 1.0:
            issues.append("DXVK command queue back-pressure is measurable")
        if underruns and any(x > 0 for x in underruns):
            issues.append("audio underrun/xrun counters are non-zero")
        if pak_skip:
            issues.append("PAK disk cache was skipped; prefetch alone does not prove redirected reads")
        print("Automatic triage:")
        if issues:
            for issue in issues:
                print("  -", issue)
        else:
            print("  - no issue crossed the analyzer thresholds; this is not proof of a fully healthy run")
        if "VK_SUBOPTIMAL_KHR" in data:
            print("WSI note: VK_SUBOPTIMAL_KHR observed; non-fatal unless accompanied by recreation/error loops.")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())

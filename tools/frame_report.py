"""Compare EFMR performance windows using only the Python standard library.

    python -B tools/frame_report.py before.log after.log --start 50 --end 170
    python -B tools/frame_report.py run.log --last 6 --format json

Times are elapsed seconds within each launch. Include whole intervals overlapping
[start, end). Percentiles belong to a single interval and cannot be pooled.
"""
import argparse
import csv
from dataclasses import dataclass, field
import json
import math
from pathlib import Path
import re
import sys

if __package__:
    from .frame_events import MATERIAL_COUNTS, VM_FIELDS, VM_TOTALS, summarize_events, timings
else:
    from frame_events import MATERIAL_COUNTS, VM_FIELDS, VM_TOTALS, summarize_events, timings


NUMBER = r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[Ee][-+]?\d+)?"
PAIR = re.compile(rf"(?:^|\s)([\w./()-]+)=({NUMBER})(?=\s|;|$)")
READY = "EFMR ready "
RELOAD_PHASES = ("save", "kernels", "activate", "graphics", "resources")
RELOAD_FIELDS = tuple(f"reload_{part}_ms" for part in RELOAD_PHASES)
SCRIPT_COUNTERS = ("errors", "dispatches", "unavailableTextures", *VM_FIELDS)
PATCH_COUNTERS = ("patched", "patchFailures")
QUEUE_TOTALS = {
    "measured": "measured_frames", "focused": "focused_frames", "over20": "frames_20ms",
    "focusedOver20": "focused_20ms", "over50": "frames_50ms",
    "submitCalls": "queue_submit_calls", "submitMs": "queue_submit_ms",
    "presentCalls": "queue_present_calls", "presentMs": "queue_present_ms",
}
QUEUE_PEAKS = {"submitMaxMs": "queue_submit_max_ms", "presentMaxMs": "queue_present_max_ms"}
OPTIONAL_COUNTS = {
    **MATERIAL_COUNTS,
    "prewarm queued=": {"queued": "prewarm_queued", "ready": "prewarm_ready",
                        "waited": "prewarm_waited", "waitMs": "prewarm_wait_ms",
                        "takenOver": "prewarm_taken_over", "failed": "prewarm_failed",
                        "evicted": "prewarm_evicted", "late": "prewarm_late",
                        "throttled": "prewarm_throttled", "queueFull": "prewarm_queue_full"},
    "compute batches=": {"batches": "compute_batches", "deviceLocal": "device_batches",
                         "avoidedSubmissions": "avoided_submissions"},
    "private passes submissions=": {"submissions": "private_submissions", "reused": "private_reused",
                                    "rejected": "private_rejected", "waitMs": "private_wait_ms"},
    "indirect calls=": {"calls": "indirect_calls", "known": "indirect_known",
                        "expandedDraws": "expanded_draws", "unresolved": "indirect_unknown",
                        "drawIndex": "indirect_draw_index", "state": "indirect_state",
                        "counter": "indirect_counter", "writable": "indirect_writable",
                        "usage": "indirect_usage", "noWrites": "indirect_no_writes",
                        "unknownBytes": "indirect_unknown_bytes", "partial": "indirect_partial",
                        "preserved": "indirect_preserved_draws", "shaderSkips": "indirect_shader_skipped_calls",
                        "shaderRecords": "indirect_shader_skipped_records"},
    "TTL requests=": {"requests": "ttl_requests", "lit": "ttl_lit", "compatibleTargets": "ttl_targets",
                      "matchingDepthCopies": "ttl_copies", "storedInputs": "ttl_inputs",
                      "estimatedFits": "ttl_estimated_fits", "limited": "ttl_budget_limited"},
    "TTL replay ": {"armed": "ttl_armed", "composed": "ttl_composed", "opaque": "ttl_opaque",
                    "ineligible": "ttl_ineligible", "pipeline": "ttl_pipeline_misses", "resources": "ttl_resource_misses"},
}


def numbers(line):
    return {k: int(v) if v.isdigit() else float(v) for k, v in PAIR.findall(line)
            if math.isfinite(float(v))}


def copy_values(row, values, fields):
    for key, column in fields.items():
        if key in values:
            row[column] = values[key]


def add_line(row, line):
    if line.startswith("native "):
        for prefix, columns in VM_TOTALS.items():
            if line.startswith(prefix):
                copy_values(row, numbers(line), {k: v + "_total" for k, v in columns.items()})
                return
    for prefix, columns in OPTIONAL_COUNTS.items():
        if line.startswith(prefix):
            copy_values(row, numbers(line), columns)
            return
    if line.startswith("game fps="):
        copy_values(row, numbers(line), {"fps": "fps", "presents/s": "presents_s",
                    "p50": "p50_ms", "p95": "p95_ms", "p99": "p99_ms", "gameLow1Fps": "game_low_1_fps"})
    elif line.startswith("game frames="):
        clock = re.search(r"\bclock=(\S+)", line)
        row["clock"] = clock[1] if clock else "?"
        copy_values(row, numbers(line), {
            "frames": "frames", "seconds": "seconds", "hash": "hash_ms_f", "script": "script_ms_f",
            "inputs": "inputs_ms_f", "vertices(included)": "vertices_included_ms_f",
            "binding": "binding_ms_f", "shader(included)": "shader_included_ms_f", "UI": "ui_ms_f",
            "uploadKB": "upload_kb_f", "constantKB": "constant_kb_f", "storageKB": "storage_kb_f",
            "bufferRefs": "buffer_refs", "refKB": "ref_kb_f",
            "reusedBlockKB": "reused_block_kb_f", "mirrorKB": "mirror_kb",
            "menus": "menus", "recorded": "menu_recorded", "replayed": "menu_replayed", "menuCPU": "menu_ms_f",
            "refreshed": "menu_refreshed", "menuWait(included)": "menu_wait_ms_f",
            "menuSubmit(included)": "menu_submit_ms_f",
            "spare": "menu_spare", "saturated": "menu_saturated",
        })
    elif line.startswith("queue driver "):
        copy_values(row, numbers(line), QUEUE_TOTALS | QUEUE_PEAKS)
    elif line.startswith("slow frame="):
        sample = numbers(line)
        if "intervalMs" in sample and "frame" in sample:
            if by := re.search(r"\bby=([PDR])\b", line):
                sample["by"] = by[1]
            row.setdefault("slow_frames", []).append(sample)
    elif line.startswith("scripts=") and "fallback=" in line:
        values = numbers(line)
        copy_values(row, values, {k: k for k in (
            "scripts", "fallback", "presents", "indexed", "hashed", "skipped", "replaced", "unavailable", "unmapped")})
        copy_values(row, values, {k: k + "_total" for k in SCRIPT_COUNTERS})
    elif line.startswith("setup interval "):
        values = numbers(line)
        row["_setup"] = True
        fields = {"graphicsSetup": "graphics_setup_ms", "patch(included)": "patch_ms",
                  "textureDecode": "decode_ms", "HLSL": "hlsl_ms", "computePipelines": "compute_pipelines_ms",
                  "firstUse": "first_use_ms", "background": "background_ms", "reloadHits": "reload_hits"}
        # Preserve newly introduced counters without guessing whether they add up.
        row.update((fields.get(k, "setup_" + k), v) for k, v in values.items())
    elif line.startswith("variants "):
        row.update(("variants_" + k, v) for k, v in numbers(line).items())
    elif line.startswith("slowest frame="):
        row.update(("slowest_" + k, v) for k, v in numbers(line).items())
    elif line.startswith("memory MiB "):
        values = numbers(line)
        if values.get("budget", 0) > 0 and "usage" in values:
            row["usage_mib"] = values["usage"]
            row["headroom_mib"] = values["budget"] - values["usage"]
            row["budget_mib"] = values["budget"]
        copy_values(row, values, {"capacity": "capacity_mib", "fileImages": "files_mib",
                    "sharedFiles": "shares", "evictedFiles": "evicted", "released": "released_mib",
                    "reusedImages": "reused_images", "changedImages": "changed_images"})
    elif line.startswith("draw lock "):
        copy_values(row, numbers(line), {"waits": "lock_waits", "ms/frame": "lock_ms_f", "longestMs": "lock_max_ms"})
    elif line.startswith("compute CPU ms/frame "):
        copy_values(row, numbers(line), {
            "submit": "submit_ms_f", "fence": "fence_ms_f", "imageFence": "image_fence_ms_f",
            "core": "core_ms_f", "readback": "readback_ms_f", "readbackKB": "readback_kb_f",
            "inputKB/frame": "compute_input_kb_f", "GPU": "gpu_dispatches", "images": "compute_images",
            "hostReplays": "host_replays", "replayCopyKB/frame": "replay_copy_kb_f",
            "small": "small", "cpuHead": "cpu_head", "gpuHead": "gpu_head",
            "cpuWeighted": "cpu_weighted", "gpuWeighted": "gpu_weighted",
            "cpuShape": "cpu_shape", "zeroShape": "zero_shape", "gpuShape": "gpu_shape",
        })
    elif line.startswith("compute samples="):
        values = numbers(line.replace("GPU us/sample=", "gpu_us=").replace("CPU fence us/sample=", "wait_us="))
        copy_values(row, values, {"samples": "compute_samples", "gpu_us": "gpu_us_sample", "wait_us": "fence_us_sample"})
    elif line.startswith("mesh hits="):
        copy_values(row, numbers(line), {"residentUploadKB/frame": "resident_upload_kb_f",
                                         "streamedKB/frame": "streamed_kb_f", "residentKB": "resident_kb",
                                         "fileUploadKB": "mesh_upload_kb", "reloadHits": "mesh_reuses",
                                         "reloadSavedKB": "mesh_saved_kb", "reloadChanged": "mesh_changes"})
    elif line.startswith("texture uploads "):
        copy_values(row, numbers(line), {"KB": "texture_hash_kb", "ms": "texture_hash_ms", "views": "restored_views"})
    elif line.startswith("snapshot hits="):
        values = numbers(line.partition(";")[0].replace("patch failures=", "patchFailures="))
        copy_values(row, values, {k: k + "_total" for k in PATCH_COUNTERS})
        if listed := timings(line):
            row["shader_times"] = listed
    elif line.startswith("fallback "):
        if reason := re.fullmatch(r"fallback (\d+) x (.+)", line):
            row.setdefault("fallback_reasons", {})[reason[2]] = int(reason[1])
    elif reason := re.fullmatch(r"(\d+) x (.+)", line):
        # diagnostics() prints the current VM's cumulative top five, not
        # necessarily the reasons for this window's individual failures.
        row.setdefault("script_diagnostics_total", {})[reason[2]] = int(reason[1])


@dataclass
class Session:
    version: str = "?"
    build: str = ""
    windows: list = field(default_factory=list)
    partial_lines: int = 0
    skipped: int = 0
    elapsed: float = 0
    previous: dict = field(default_factory=dict)
    reloads: int = 0
    pending_events: dict = field(default_factory=dict)
    fallback_packs: int | None = None

    @property
    def revision(self):
        return int(self.version.split(".")[-1]) if re.fullmatch(r"1\.1\.0\.\d+", self.version) else 0

    def finish(self, row, complete=False):
        if row is None:
            return
        start = self.elapsed
        self.elapsed = round(self.elapsed + max(row.get("seconds", 0), 0), 9)
        required = ("fps", "presents_s", "p50_ms", "p95_ms", "p99_ms", "frames", "fallback")
        # Since .63 the submissions line terminates every report. The live
        # stream is flushed several times before that line is written.
        if (self.elapsed <= start or not all(k in row for k in required)
                or (self.revision >= 63 and not complete)):
            self.skipped += 1
            return
        row.update(window=len(self.windows) + self.skipped + 1, start_s=start, end_s=self.elapsed)
        row["reloads"] = self.reloads
        row.update(self.pending_events)
        self.pending_events.clear()
        if self.fallback_packs is not None:
            row["fallback_packs"] = self.fallback_packs
        resets = ["F10"] if self.reloads else []
        # VM statistics are cumulative. Draw fallback and GPU dispatches
        # already cover just this interval. F10 replaces only the VM.
        for group, label in ((SCRIPT_COUNTERS, "script"), (PATCH_COUNTERS, "patch")):
            current = {k: row[k + "_total"] for k in group if k + "_total" in row}
            dropped = any(v < self.previous.get(k, 0) for k, v in current.items())
            if dropped:
                resets.append(label)
            for k, v in current.items():
                row[k] = v - (0 if dropped else self.previous.get(k, 0))
                self.previous[k] = v
        row["reset"] = "+".join(resets)
        self.reloads = 0
        if not row.pop("_setup", False) and self.revision >= 52:
            # The runtime omits the entire setup line on idle intervals.
            row.update(graphics_setup_ms=0, patch_ms=0, decode_ms=0, hlsl_ms=0,
                       first_use_ms=0, compute_pipelines_ms=0, background_ms=0)
        if "graphics_setup_ms" in row:
            row["graphics_ms_s"] = row["graphics_setup_ms"] / row["seconds"]
        self.windows.append(row)


def parse(stream):
    """Read a binary log stream without retaining individual draw observations."""
    session = Session()
    partial = None
    for raw in stream:
        if not raw.endswith(b"\n"):
            session.partial_lines += 1
            continue
        if raw.startswith((b"passes ", b"transition ")):
            continue
        line = raw.decode("utf-8-sig", errors="replace").strip()
        if line.startswith(READY):
            session.finish(partial)
            if session.version != "?" or session.windows or session.skipped:
                yield session
            name, _, build = line[len(READY):].partition(" ")
            session, partial = Session(name, build), None
        elif line.startswith("scripts=") and "instructions=" in line:
            session.fallback_packs = numbers(line).get("fallbackPacks")
        elif line.startswith("F10 reloaded "):
            session.finish(partial)
            partial = None
            session.reloads += 1
            session.fallback_packs = numbers(line).get("fallbackPacks")
            for key in SCRIPT_COUNTERS:
                session.previous.pop(key, None)
        elif line.startswith("F10 ms "):
            times = numbers(line)
            if "background" in times and "switch" in times and min(times["background"], times["switch"]) >= 0:
                events = session.pending_events
                for part in ("background", "switch", *RELOAD_PHASES):
                    if part not in times or times[part] < 0:
                        continue
                    key = f"reload_{part}_ms"
                    events[key] = events.get(key, 0) + times[part]
                events["reload_longest_ms"] = max(events.get("reload_longest_ms", 0), times["switch"])
        elif line.startswith("F10 kept current scripts"):
            events = session.pending_events
            events["reload_failures"] = events.get("reload_failures", 0) + 1
        elif line.startswith("game fps="):
            session.finish(partial)
            partial = {}
            add_line(partial, line)
        elif partial is not None:
            if line.startswith("frame submissions "):
                session.finish(partial, complete=True)
                partial = None
            else:
                add_line(partial, line)
    session.finish(partial)
    yield session


def summarize(rows):
    """Aggregate counts and times, never average FPS or per-interval percentiles."""
    seconds = sum(r["seconds"] for r in rows)
    frames = sum(r["frames"] for r in rows)
    worst = max(rows, key=lambda r: r["p99_ms"])
    out = dict(windows=len(rows), start_s=rows[0]["start_s"], end_s=rows[-1]["end_s"],
               seconds=seconds, frames=frames, fps=frames / seconds,
               presents_s=sum(r.get("presents", r["presents_s"] * r["seconds"]) for r in rows) / seconds,
               worst_window=worst["window"], worst_p99_ms=worst["p99_ms"],
               counter_resets=sum(bool(r["reset"]) for r in rows))
    common = set(rows[0]).intersection(*rows[1:])
    summarize_events(out, rows)
    totals = ("presents", "fallback", "errors", "dispatches", "unavailableTextures", "patchFailures",
              "reloads", "graphics_setup_ms", "patch_ms", "hlsl_ms", "decode_ms", "compute_pipelines_ms",
              "lock_waits", "gpu_dispatches", "host_replays", "texture_hash_ms", "texture_hash_kb",
              "cpu_shape", "zero_shape", "gpu_shape", "buffer_refs", "cpu_weighted", "gpu_weighted",
              "mesh_upload_kb", "mesh_reuses", "mesh_saved_kb", "mesh_changes",
              "menu_refreshed", "menu_spare", "menu_saturated", *QUEUE_TOTALS.values())
    for key in totals:
        if key in common:
            out[key] = sum(r[key] for r in rows)
    # These event lines are absent on idle intervals. Missing launch-wide
    # metrics stay absent for builds that did not support them.
    sparse = {field for group in OPTIONAL_COUNTS.values() for field in group.values()}
    sparse.update(("reload_switch_ms", "reload_background_ms", "reload_hits", "reload_failures", *RELOAD_FIELDS))
    for key in sorted(sparse):
        if any(key in row for row in rows):
            out[key] = sum(row.get(key, 0) for row in rows)
    if "reload_switch_ms" in out:
        out["reload_longest_ms"] = max(row.get("reload_longest_ms", 0) for row in rows)
    for key in sorted(common):
        if key.endswith("_f") and frames:
            out[key] = sum(r[key] * r["frames"] for r in rows) / frames
    for key in ("usage_mib", "files_mib", "headroom_mib"):
        if key in common:
            values = (r[key] for r in rows)
            if key == "headroom_mib":
                out["min_" + key] = min(values)
            else:
                out["max_" + key] = max(values)
    for key in ("shares", "evicted", "released_mib", "reused_images", "changed_images"):
        if key in common:
            out[key] = sum(r[key] for r in rows)
    if "graphics_setup_ms" in out:
        out["graphics_ms_s"] = out["graphics_setup_ms"] / seconds
    if "errors" in out:
        out["zero_new_errors"] = out["errors"] == 0
    for key in ("lock_max_ms", *QUEUE_PEAKS.values()):
        if key in common:
            out[key] = max(r[key] for r in rows)
    if "fallback_packs" in common:
        out["max_fallback_packs"] = max(r["fallback_packs"] for r in rows)
    samples = sum(r.get("compute_samples", 0) for r in rows)
    if samples:
        out["compute_samples"] = samples
        for key in ("gpu_us_sample", "fence_us_sample"):
            sampled = [r for r in rows if r.get("compute_samples")]
            if all(key in r for r in sampled):
                out[key] = sum(r[key] * r["compute_samples"] for r in sampled) / samples
    slowest = max(rows, key=lambda r: r.get("slowest_intervalMs", 0))
    out.update((k, v) for k, v in slowest.items() if k.startswith("slowest_"))
    # The longest interval often spans startup. Inspect the maximum
    # driver cost across the sampled slow frames independently. Keep
    # edited and mixed times paired with that frame, never pooled.
    peak = max(rows, key=lambda r: r.get("slowest_gamePipelineMs", -1))
    if "slowest_gamePipelineMs" in peak:
        out.update(("pipeline_" + k[8:], v) for k, v in peak.items() if k.startswith("slowest_"))
    for key in ("deferred", "immediate", "candidates", "built", "failed", "createMs", "longestMs", "firstDrawMs", "firstPatchMs"):
        column = "variants_" + key
        if any(column in r for r in rows):
            out[column] = (max if key == "longestMs" else sum)(r.get(column, 0) for r in rows)
    return out


def select(session, start=0, end=math.inf, last=None, windows=(1, math.inf)):
    kept = [r for r in session.windows if r["end_s"] > start and r["start_s"] < end
            and windows[0] <= r["window"] <= windows[1]]
    return kept[-last:] if last else kept


def fmt(value):
    if value is None or value == "":
        return "-"
    return f"{value:.5g}" if isinstance(value, float) else str(value)


def table(report, summary_only):
    s = report["summary"]
    print(f'[{report["log"]}] {report["version"]} {report["build"]}  '
          f'incomplete={report["skipped"]} partial-lines={report["partial_lines"]}')
    if not s:
        print("No complete windows selected.")
        return
    if not summary_only:
        columns = ("window", "start_s", "end_s", "clock", "frames", "fps", "presents_s",
                   "p50_ms", "p95_ms", "p99_ms", "graphics_setup_ms", "patch_ms",
                   "core_ms_f", "submit_ms_f", "fence_ms_f", "image_fence_ms_f",
                   "lock_ms_f", "lock_max_ms", "upload_kb_f", "compute_input_kb_f", "readback_kb_f",
                   "host_replays", "replay_copy_kb_f",
                   "readback_ms_f", "fallback", "errors", "patchFailures", "reset")
        if "variants_createMs" in s:
            columns += ("variants_built", "variants_failed", "variants_createMs", "variants_longestMs")
        if "slowest_intervalMs" in s:
            columns += ("slowest_intervalMs", "slowest_gamePipelineMs", "slowest_setupMs", "slowest_firstDrawMs")
        if "max_files_mib" in s:
            columns += ("usage_mib", "budget_mib", "files_mib", "evicted", "released_mib")
        columns += tuple(k for k in ("game_low_1_fps", "frames_20ms", "focused_20ms", "frames_50ms",
                                     *QUEUE_PEAKS.values(), "menu_spare", "menu_saturated") if k in report["windows"][0])
        for prefix, group in OPTIONAL_COUNTS.items():
            if prefix in MATERIAL_COUNTS:
                continue
            columns += tuple(key for key in group.values() if key in s)
        columns += tuple(k for k in ("reload_switch_ms", "reload_background_ms", "reload_hits",
                                     "reload_failures") if k in s)
        print(" ".join(columns))
        for r in report["windows"]:
            print(" ".join(fmt(r.get(k)) for k in columns))
            if r.get("errors") and r.get("script_diagnostics_total"):
                print("  VM diagnostics (cumulative)", r["script_diagnostics_total"])
            if r.get("fallback_reasons"):
                print("  Draw fallback", r["fallback_reasons"])
            for sample in r.get("slow_frames", []):
                print("  Slow frame", *[f"{k}={fmt(v)}" for k, v in sample.items()])
    for label, keys in (
        ("Summary", "windows start_s end_s seconds frames fps presents_s worst_window worst_p99_ms"),
        ("Setup", "graphics_setup_ms patch_ms graphics_ms_s hlsl_ms compute_pipelines_ms decode_ms"),
        ("Compute", "gpu_dispatches host_replays replay_copy_kb_f submit_ms_f fence_ms_f image_fence_ms_f core_ms_f readback_ms_f"),
        ("Transfers", "upload_kb_f reused_block_kb_f buffer_refs ref_kb_f compute_input_kb_f readback_kb_f lock_waits lock_ms_f lock_max_ms"),
        ("Weighted", "cpu_weighted gpu_weighted"),
        ("File meshes", "mesh_upload_kb mesh_reuses mesh_saved_kb mesh_changes"),
        ("Health", "fallback max_fallback_packs errors zero_new_errors patchFailures reloads counter_resets"),
        ("Variants", "variants_deferred variants_immediate variants_candidates variants_built variants_failed variants_createMs variants_longestMs variants_firstDrawMs variants_firstPatchMs"),
        ("Slowest", "slowest_frame slowest_intervalMs slowest_gamePipelineMs slowest_setupMs slowest_firstDrawMs"),
        ("Peak sampled pipeline cost", "pipeline_frame pipeline_intervalMs pipeline_gamePipelineMs pipeline_editedOnlyMs pipeline_mixedMs pipeline_firstDrawMs pipeline_gameCache pipeline_privateCache pipeline_editedPrivate"),
        ("Memory", "max_usage_mib min_headroom_mib max_files_mib shares evicted released_mib reused_images changed_images"),
    ):
        if label == "Variants" and "variants_built" not in s:
            continue
        if label == "Weighted" and "cpu_weighted" not in s:
            continue
        if label == "File meshes" and "mesh_upload_kb" not in s:
            continue
        if label == "Slowest" and "slowest_intervalMs" not in s:
            continue
        if label == "Peak sampled pipeline cost" and "pipeline_gamePipelineMs" not in s:
            continue
        if label == "Memory" and "max_files_mib" not in s:
            continue
        print("  " + label, " ".join(f"{k}={fmt(s.get(k))}" for k in keys.split()))
    events = ("reload_switch_ms", "reload_longest_ms", "reload_background_ms", "reload_hits", "reload_failures", *RELOAD_FIELDS)
    additional = [("F10", events), ("Character", VM_FIELDS),
                  ("Menu", ("menus", "menu_recorded", "menu_replayed", "menu_ms_f", "menu_spare",
                            "menu_saturated", "menu_wait_ms_f", "menu_submit_ms_f")),
                  ("Queue", (*QUEUE_TOTALS.values(), *QUEUE_PEAKS.values()))]
    for prefix, group in OPTIONAL_COUNTS.items():
        additional.append((prefix.split()[0].rstrip("="), group.values()))
    for label, keys in additional:
        if any(k in s for k in keys):
            print("  " + label, " ".join(f"{k}={fmt(s[k])}" for k in keys if k in s))
    for stat in s.get("listed_shaders", ()):
        print(f'  Listed shader {stat["shader"]} cpu_ms={fmt(stat["cpu_ms"])} calls={stat["calls"]} windows={stat["windows"]}')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", type=Path, nargs="+")
    parser.add_argument("--start", type=float, default=0, help="elapsed seconds, start of overlap range")
    parser.add_argument("--end", type=float, default=math.inf, help="elapsed seconds, exclusive end")
    parser.add_argument("--windows", metavar="FIRST:LAST", help="inclusive, 1-based interval numbers")
    parser.add_argument("--last", type=int, help="last N selected intervals per launch")
    parser.add_argument("--summary-only", action="store_true")
    parser.add_argument("--format", choices=("text", "csv", "json"), default="text")
    args = parser.parse_args(argv)
    if not (0 <= args.start < args.end) or (args.last is not None and args.last <= 0):
        parser.error("expected 0 <= start < end and a positive --last")
    bounds = (1, math.inf)
    if args.windows:
        if not re.fullmatch(r"\d+:\d+", args.windows):
            parser.error("use --windows FIRST:LAST")
        bounds = tuple(map(int, args.windows.split(":")))
        if not 1 <= bounds[0] <= bounds[1]:
            parser.error("invalid window range")
    reports = []
    for index, path in enumerate(args.logs, 1):
        try:
            with path.open("rb") as stream:
                for run, session in enumerate(parse(stream), 1):
                    rows = select(session, args.start, args.end, args.last, bounds)
                    report = dict(log=f"{index}:{path.name}#{run}", version=session.version, build=session.build,
                                  partial_lines=session.partial_lines, skipped=session.skipped,
                                  summary=summarize(rows) if rows else {})
                    if not args.summary_only:
                        report["windows"] = rows
                    reports.append(report)
        except OSError as exc:
            parser.error(str(exc))
    if args.format == "json":
        print(json.dumps(reports, ensure_ascii=False, indent=2, allow_nan=False))
    elif args.format == "csv":
        flat = []
        for report in reports:
            meta = {k: v for k, v in report.items() if k not in ("summary", "windows")}
            flat.extend(meta | row for row in report.get("windows", [report["summary"]]))
        if flat:
            writer = csv.DictWriter(sys.stdout, fieldnames=list(dict.fromkeys(k for row in flat for k in row)),
                                    lineterminator="\n")
            writer.writeheader()
            writer.writerows(flat)
    else:
        print("Full intervals; _f = per game frame; patch included in graphics_setup_ms; "
              "errors = counter deltas; '-' = unavailable. Percentiles are per window.")
        for report in reports:
            table(report, args.summary_only)
        if len(reports) > 1:
            columns = ("seconds", "fps", "presents_s", "worst_p99_ms", "graphics_ms_s",
                       "core_ms_f", "fence_ms_f", "lock_ms_f", "fallback", "errors")
            print("\nlog", *columns)
            for report in reports:
                print(report["log"], *(fmt(report["summary"].get(k)) for k in columns))
    return 0 if any(r["summary"] for r in reports) else 1


if __name__ == "__main__":
    sys.exit(main())

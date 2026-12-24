"""Per-window counters for native character rendering and recorded compute timings."""

import math
import re

VM_TOTALS = {
    "native shape totals ": {"built": "shape_builds", "reused": "shape_reuses"},
    "native identity totals ": {"original": "identity_original", "ambiguous": "identity_ambiguous",
                                "recycled": "identity_recycled"},
    "native rig totals ": {"imports": "bone_imports", "reused": "bone_reuses", "rejected": "bone_rejected",
                           "retained": "bone_retained"},
    "native vertex totals ": {"reads": "vertex_reads", "shared": "vertex_shared", "MiB": "vertex_mib"},
}
VM_FIELDS = tuple(name for group in VM_TOTALS.values() for name in group.values())
MATERIAL_COUNTS = {
    "custom graphics ": {"built": "custom_built", "rejected": "custom_rejected",
                         "recorded": "custom_draws", "retainedMesh": "retained_mesh_draws"},
    "nativeDraws=": {"nativeDraws": "native_draws", "nativeGlow": "glow_draws", "unavailableGlow": "glow_failures",
                     "glowAuxiliary": "glow_auxiliary", "glowMissingUV": "glow_missing_uv", "glowOtherUV": "glow_other_uv"},
    "nativeNoFade=": {"nativeNoFade": "no_fade_draws"},
    "cutouts=": {"cutouts": "cutout_draws", "unavailableCutouts": "cutout_failures", "discardMaps": "discard_maps"},
    "rainMaps=": {"rainMaps": "rain_maps", "rainSamples": "rain_samples", "unavailableRain": "rain_failures"},
    "instance windows ": {"checked": "checked_instances", "changed": "changed_instances",
                          "unavailable": "unknown_instances"},
    "texture sources ": {"saved": "saved_uploads", "hits": "retained_uploads", "stale": "stale_uploads"},
}

# The runtime lists only the six most expensive programs in each interval.
# The cost is CPU wall time, including any waits inside the compute call.
TIMING = re.compile(r"(.+?)\s+([0-9.+eE-]+)ms/([0-9]{1,18})(?:\s+|$)")


def timings(line):
    tail = line.partition("shader CPU ms/frame and interval calls:")[2].strip()
    results = []
    while tail:
        item = TIMING.match(tail)
        if not item:
            break
        try:
            cost = float(item[2])
        except ValueError:
            break
        if math.isfinite(cost) and cost >= 0:
            results.append({"shader": item[1], "cpu_ms_f": cost, "calls": int(item[3])})
        tail = tail[item.end():]
    return results


def summarize_events(out, rows):
    totals = {}
    for row in rows:
        for item in row.get("shader_times", []):
            name = item["shader"]
            slot = totals.setdefault(name, dict(shader=name, cpu_ms=0, calls=0, windows=0))
            slot["cpu_ms"] += item["cpu_ms_f"] * row["frames"]
            slot["calls"] += item["calls"]
            slot["windows"] += 1
    if totals:
        out["listed_shaders"] = sorted(totals.values(), key=lambda x: (-x["cpu_ms"], x["shader"]))[:6]
    for key in VM_FIELDS:
        values = [r[key] for r in rows if key in r]
        if values:
            out[key] = sum(values)
    for name in ("menus", "menu_recorded", "menu_replayed"):
        if all(name in r for r in rows):
            out[name] = sum(r[name] for r in rows)

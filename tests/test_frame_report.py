"""Small in-memory log fragments, including a live writer's incomplete tail."""

from contextlib import redirect_stdout
from io import BytesIO, StringIO
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import frame_report as report


HEADER = "EFMR ready 1.1.0.90 example\nscripts=8000 instructions=10 fallbackPacks=0\n"


def window(frames=100, seconds=10, errors=0, dispatches=40, p99=16, fallback=0, extra=""):
    return (f"game fps={frames/seconds} presents/s={2*frames/seconds} game frame ms p50=7 p95=10 p99={p99}\n"
            f"game frames={frames} clock=submit seconds={seconds} ms/frame script=1 uploadKB=80\n"
            f"scripts=15 fallback={fallback} dispatches={dispatches} errors={errors} presents={2*frames}\n"
            f"{extra}"
            "draw lock waits=10 ms/frame=4e-05 longestMs=0.1\n"
            "snapshot hits=3 patched=20 patch failures=1; shader CPU ms/frame and interval calls:\n"
            "frame submissions scripts=100 signalled=100 earlierBatches=0\n")


def parse(data):
    return list(report.parse(BytesIO(data.encode())))


class FrameReportTests(unittest.TestCase):
    def test_queue_totals_and_slow_frames_do_not_double_count_the_calls(self):
        first = ("queue driver measured=99 focused=95 over20=8 focusedOver20=7 over50=1 "
                 "submitCalls=150 submitMs=40 submitMaxMs=7 presentCalls=396 presentMs=210 presentMaxMs=18\n"
                 "slow frame=81 intervalMs=56 by=P focus=1 thread=1200 presentMs=20 scriptMs=4\n"
                 "slow frame=76 intervalMs=29 by=D focus=0 thread=14 presentMs=10 scriptMs=3\n"
                 "prewarm queued=1 ready=2 evicted=1 late=0 throttled=2 queueFull=3\n")
        second = ("queue driver measured=100 focused=100 over20=0 focusedOver20=0 over50=0 "
                  "submitCalls=120 submitMs=21 submitMaxMs=2 presentCalls=400 presentMs=200 presentMaxMs=8\n")
        session, = parse(HEADER + window(extra=first) + window(extra=second))
        rows = session.windows
        self.assertEqual([s["by"] for s in rows[0]["slow_frames"]], ["P", "D"])
        self.assertNotIn("slow_frames", rows[1])
        totals = report.summarize(rows)
        self.assertEqual((totals["measured_frames"], totals["focused_20ms"]), (199, 7))
        self.assertEqual((totals["queue_submit_calls"], totals["queue_submit_ms"]), (270, 61))
        self.assertEqual((totals["queue_present_max_ms"], totals["queue_present_ms"]), (18, 410))
        self.assertEqual((totals["prewarm_evicted"], totals["prewarm_queue_full"]), (1, 3))

    def test_game_lows_stay_per_window_and_prewarm_events_are_sparse(self):
        one = window(extra="prewarm queued=4 ready=2 waited=1 waitMs=3.5 takenOver=1 failed=0\n")
        data = (one + window()).replace("p99=16", "p99=16 gameLow1Fps=42").replace(
            "uploadKB=80", "uploadKB=80 refreshed=5 menuWait(included)=0.1 menuSubmit(included)=0.2")
        session, = parse(HEADER + data)
        self.assertEqual(session.windows[0]["game_low_1_fps"], 42)
        summary = report.summarize(session.windows)
        self.assertNotIn("game_low_1_fps", summary)
        self.assertEqual((summary["prewarm_ready"], summary["prewarm_wait_ms"]), (2, 3.5))
        self.assertEqual((summary["menu_refreshed"], summary["menu_submit_ms_f"]), (10, 0.2))

    def test_mesh_uploads_are_counted_once_per_interval_and_separate_from_shader_reuse(self):
        metrics = ("mesh hits=10 scans=1 fileUploadKB=7 reloadHits=2 reloadSavedKB=12 reloadChanged=1\n"
                   "setup interval ms HLSL=0 reloadHits=206\n")
        session, = parse(HEADER + window(extra=metrics) + window(extra=metrics))
        totals = report.summarize(session.windows)
        self.assertEqual((totals["mesh_upload_kb"], totals["mesh_saved_kb"]), (14, 24))
        self.assertEqual((totals["mesh_reuses"], totals["mesh_changes"], totals["reload_hits"]), (4, 2, 412))

    def test_auxiliary_glow_and_alternate_uv_are_separate_from_bound_glow(self):
        old = "nativeDraws=8 nativeGlow=4 unavailableGlow=3\n"
        new = ("nativeDraws=8 nativeGlow=4 unavailableGlow=2 glowAuxiliary=1 "
               "glowAuxPS=12/1 glowMissingUV=2 glowOtherUV=1 glowInputs=8/8\n")
        session, = parse(HEADER + window(extra=old) + window(extra=new))
        self.assertNotIn("glow_auxiliary", session.windows[0])
        stats = report.summarize(session.windows)
        self.assertEqual((stats["glow_draws"], stats["glow_failures"]), (8, 5))
        self.assertEqual((stats["glow_auxiliary"], stats["glow_missing_uv"], stats["glow_other_uv"]), (1, 2, 1))

    def test_actor_deltas_and_listed_compute_times_do_not_double_count(self):
        def scene(n):
            return (f"native rig totals imports={n} reused={n} rejected=1 retained={n}\n"
                    f"native identity totals original={n} ambiguous=0 recycled=0\n"
                    f"native shape totals built=1 reused={n}\n"
                    "nativeDraws=5 nativeGlow=3 unavailableGlow=1\n"
                    "custom graphics built=2 rejected=1 recorded=3 retainedMesh=1\n")
        raw = HEADER + window(extra=scene(4)) + window(extra=scene(10))
        raw += "F10 reloaded 10 scripts nativeEntries=5 fallbackPacks=0\n" + window(extra=scene(20))
        raw = raw.replace("interval calls:\n", "interval calls: Fit A.hlsl 0.4ms/5 B.hlsl 0.02ms/4\n")
        session, = parse(raw)
        self.assertEqual([row["bone_imports"] for row in session.windows], [4, 6, 20])
        self.assertEqual([row["bone_retained"] for row in session.windows], [4, 6, 20])
        stats = report.summarize(session.windows)
        self.assertEqual((stats["bone_rejected"], stats["shape_builds"], stats["native_draws"]), (2, 2, 15))
        self.assertEqual((stats["identity_original"], stats["glow_failures"]), (30, 3))
        self.assertEqual((stats["custom_draws"], stats["retained_mesh_draws"]), (9, 3))
        self.assertEqual(stats["listed_shaders"][0], dict(shader="Fit A.hlsl", calls=15, cpu_ms=120, windows=3))
        self.assertNotIn("rain_samples", stats)

    def test_sparse_compute_and_pass_counters_and_separate_reload_costs(self):
        extra = ("compute batches=2 deviceLocal=1 avoidedSubmissions=38\n"
                 "indirect calls=9 known=6 expandedDraws=10 unresolved=2 drawIndex=1 "
                 "state=0 counter=1 writable=1 usage=0 noWrites=0 unknownBytes=0 partial=1 preserved=4\n"
                 "TTL requests=8 lit=4 compatibleTargets=3 matchingDepthCopies=1 storedInputs=2 estimatedFits=0 limited=1\n"
                 "TTL replay armed=3 composed=2 opaque=1 ineligible=1 pipeline=2 resources=3\n"
                 "setup interval ms HLSL=0 reloadHits=206\n")
        reloads = ("F10 reloaded 7553 scripts nativeEntries=260 fallbackPacks=0\n"
                   "F10 ms background=2300 switch=9.2\n"
                   "F10 reloaded 7553 scripts nativeEntries=260 fallbackPacks=0\n"
                   "F10 ms background=2400 switch=11.1 save=2 kernels=3 activate=4 graphics=1 resources=1.1\n"
                   "F10 kept current scripts because background loading failed\n")
        session, = parse(HEADER.replace(".90", ".127") + window() + reloads + window(extra=extra) + window())
        stats = report.summarize(session.windows)
        self.assertAlmostEqual(stats["reload_switch_ms"], 20.3)
        self.assertEqual((stats["reload_longest_ms"], stats["reload_background_ms"]), (11.1, 4700))
        self.assertEqual((stats["reload_activate_ms"], stats["reload_resources_ms"]), (4, 1.1))
        self.assertEqual((stats["reloads"], stats["reload_failures"], stats["reload_hits"]), (2, 1, 206))
        self.assertEqual((stats["compute_batches"], stats["device_batches"], stats["avoided_submissions"]), (2, 1, 38))
        self.assertEqual((stats["indirect_calls"], stats["indirect_unknown"]), (9, 2))
        self.assertEqual((stats["indirect_counter"], stats["indirect_writable"]), (1, 1))
        self.assertEqual((stats["indirect_partial"], stats["indirect_preserved_draws"]), (1, 4))
        self.assertEqual((stats["ttl_requests"], stats["ttl_copies"], stats["ttl_budget_limited"]), (8, 1, 1))
        self.assertEqual((stats["ttl_armed"], stats["ttl_composed"], stats["ttl_opaque"]), (3, 2, 1))
        self.assertEqual((stats["ttl_ineligible"], stats["ttl_pipeline_misses"], stats["ttl_resource_misses"]), (1, 2, 3))
        last = report.summarize(session.windows[-1:])
        self.assertNotIn("reload_switch_ms", last)
        self.assertNotIn("ttl_requests", last)

    def test_window_memory_pressure_and_absent_extension(self):
        first = window(extra="memory MiB usage=1100 budget=1024 fileImages=420 sharedFiles=2 evictedFiles=0 released=0 reusedImages=9 changedImages=0\n")
        second = window(extra="memory MiB usage=960 budget=1000 fileImages=280 sharedFiles=3 evictedFiles=4 released=140 reusedImages=1 changedImages=3\n")
        session, = parse(HEADER + first + second)
        summary = report.summarize(session.windows)
        self.assertEqual((summary["min_headroom_mib"], summary["max_files_mib"]), (-76, 420))
        self.assertEqual((summary["shares"], summary["evicted"], summary["released_mib"]), (5, 4, 140))
        self.assertEqual((summary["reused_images"], summary["changed_images"]), (10, 3))
        absent, = parse(HEADER + window(extra="memory MiB usage=0 budget=0 fileImages=64\n"))
        self.assertNotIn("max_usage_mib", report.summarize(absent.windows))

    def test_units_and_variable_length_windows(self):
        first = ("setup interval ms graphicsSetup=1333 patch(included)=50 textureDecode=24\n"
                 "variants deferred=4 immediate=1 candidates=8 built=2 failed=0 createMs=99 longestMs=60 firstDrawMs=23 firstPatchMs=2\n"
                 "slowest frame=54 intervalMs=380 gamePipelineMs=32 setupMs=8 firstDrawMs=1\n"
                 "compute samples=2 GPU us/sample=50 CPU fence us/sample=100\n"
                 "compute CPU ms/frame submit=.25 fence=.5 imageFence=.2 core=4 readback=.1 "
                 "readbackKB=8 interval GPU=6 hostReplays=31 replayCopyKB/frame=3.5 inputKB/frame=12\n")
        second = ("slowest frame=302 intervalMs=220 gamePipelineMs=79 setupMs=1 firstDrawMs=10 "
                  "gameCache=4 privateCache=6 editedPrivate=5 editedOnlyMs=72 mixedMs=4\n"
                  "compute samples=6 GPU us/sample=10 CPU fence us/sample=20\n"
                  "compute CPU ms/frame submit=0 fence=0 core=1 readback=0 readbackKB=4 interval GPU=0 hostReplays=19 replayCopyKB/frame=1.5\n")
        session, = parse(HEADER + window(100, 10, extra=first) + window(300, 15, p99=200, extra=second))
        a, b = session.windows
        self.assertEqual(b["graphics_setup_ms"], 0)
        self.assertEqual(a["compute_input_kb_f"], 12)
        self.assertEqual((a["host_replays"], a["replay_copy_kb_f"]), (31, 3.5))
        self.assertEqual(a["lock_ms_f"], 4e-5)
        s = report.summarize(session.windows)
        self.assertEqual((s["fps"], s["presents_s"]), (16, 32))
        self.assertEqual((s["graphics_setup_ms"], s["patch_ms"]), (1333, 50))
        self.assertEqual((s["variants_longestMs"], s["lock_max_ms"]), (60, .1))
        self.assertEqual((s["variants_firstDrawMs"], s["variants_firstPatchMs"]), (23, 2))
        self.assertEqual((s["slowest_frame"], s["slowest_gamePipelineMs"], s["slowest_firstDrawMs"]), (54, 32, 1))
        self.assertEqual((s["pipeline_frame"], s["pipeline_gamePipelineMs"], s["pipeline_editedOnlyMs"]), (302, 79, 72))
        self.assertEqual((s["pipeline_gameCache"], s["pipeline_privateCache"], s["pipeline_editedPrivate"]), (4, 6, 5))
        self.assertNotIn("slowest_editedOnlyMs", s)
        self.assertEqual((s["gpu_dispatches"], s["gpu_us_sample"]), (6, 20))
        self.assertEqual((s["host_replays"], s["replay_copy_kb_f"]), (50, 2))
        self.assertEqual((s["core_ms_f"], s["readback_kb_f"]), (1.75, 5))
        self.assertEqual((s["worst_window"], s["worst_p99_ms"]), (2, 200))
        self.assertNotIn("p99_ms", s)
        self.assertTrue(s["zero_new_errors"])
        self.assertEqual(report.select(session, 10, 20), [b])
        self.assertEqual(report.select(session, 9, 11), [a, b])
        self.assertEqual(report.select(session, last=1), [b])

    def test_shared_buffers_and_weighted_imports(self):
        def sample(frames, refs, kib, cpu, gpu):
            raw = window(frames=frames, extra=f"compute CPU ms/frame cpuWeighted={cpu} gpuWeighted={gpu}\n")
            return raw.replace("uploadKB=80", f"uploadKB=80 bufferRefs={refs} refKB={kib}")
        run, = parse(HEADER + sample(60, 11, 12, 3, 1) + sample(120, 4, 3, 5, 0))
        s = report.summarize(run.windows)
        self.assertEqual((s["buffer_refs"], s["ref_kb_f"]), (15, 6))
        self.assertEqual((s["cpu_weighted"], s["gpu_weighted"]), (8, 1))

    def test_counter_deltas_reset_and_session_boundary(self):
        data = HEADER + window(errors=2, fallback=3, extra="2 x compute example\nfallback 3 x absent\n")
        data += window(errors=2, dispatches=50)
        data += "F10 reloaded 8000 scripts nativeEntries=26 fallbackPacks=1\n"
        data += window(errors=3, dispatches=80) + window(errors=0, dispatches=8)
        data += HEADER + window()
        a, b = parse(data)
        self.assertEqual([w["errors"] for w in a.windows], [2, 0, 3, 0])
        self.assertEqual([w["dispatches"] for w in a.windows], [40, 10, 80, 8])
        self.assertEqual([w["reset"] for w in a.windows], ["", "", "F10", "script"])
        self.assertEqual(a.windows[0]["script_diagnostics_total"], {"compute example": 2})
        self.assertEqual(a.windows[0]["fallback_reasons"], {"absent": 3})
        s = report.summarize(a.windows)
        self.assertEqual((s["errors"], s["fallback"], s["max_fallback_packs"]), (5, 3, 1))
        self.assertEqual(s["patchFailures"], 1)
        self.assertEqual(b.windows[0]["start_s"], 0)
        self.assertTrue(report.summarize(report.select(a, windows=(2, 2)))["zero_new_errors"])

    def test_unfinished_log_and_missing_fields(self):
        s, = parse(HEADER + window() + "passes 123 ...\n" + window().split("frame submissions")[0] + "frame submi")
        self.assertEqual((len(s.windows), s.skipped, s.partial_lines), (1, 1, 1))
        old, = parse(HEADER.replace(".90", ".43") + window().split("frame submissions")[0].replace(" errors=0", ""))
        summary = report.summarize(old.windows)
        self.assertNotIn("zero_new_errors", summary)
        self.assertNotIn("graphics_setup_ms", summary)

    def test_compare_same_named_logs(self):
        logs = [BytesIO((HEADER + window(n)).encode()) for n in (100, 200)]
        text = StringIO()
        with patch.object(Path, "open", side_effect=logs), redirect_stdout(text):
            status = report.main(["a/run.log", "b/run.log", "--summary-only", "--format", "json"])
        self.assertEqual(status, 0)
        a, b = json.loads(text.getvalue())
        self.assertNotEqual(a["log"], b["log"])
        self.assertEqual([a["summary"]["fps"], b["summary"]["fps"]], [10, 20])
        self.assertNotIn("windows", a)


if __name__ == "__main__":
    unittest.main()

"""Private SAP measurement tools. A probe/observation is not a replay."""

import argparse
import hashlib
import json
import math
import statistics
import struct
import subprocess
import sys
from pathlib import Path

from environment import fingerprint, identify, sha256_file
from visual import compare_images
from fixture import stage_boot_fixture
from session import inspect_session
from orchestration import compare_matrix, prepare_record, prepare_replay, compare_replays, run_replay, run_suite
from record_deployment import prepare_live_record, transact_live_record
from clip import clip_record


HEADER = struct.Struct("<8s6Iq2I")
METRICS = (
    "service", "visible", "lod", "alpha", "grass", "stencil", "text", "show",
    "wait", "prepare", "validate", "state", "select", "ranges", "capture",
    "replay", "early", "played", "text_calls", "text_hits", "show_calls", "wait_calls",
)
EVENTS = (
    "trial", "size_skip", "device_skip", "loop_skip", "contract_skip", "pipeline_skip",
    "scene_skip", "object_skip", "material_skip", "eligible", "short_run", "accepted",
    "begin_job", "state_skip", "stock", "capture_job", "matched", "normal", "fast",
    "no_recorder", "reset_pending", "callbacks_busy", "route_lost",
)
FEATURES = (
    "assets", "visible", "lod", "alpha", "packets", "replay", "early", "prelight",
    "edges", "workers", "stencil", "opaque", "packed", "static_slots", "grass", "rain",
    "collision", "refine", "contacts", "bounds", "ray", "placement", "scan", "ped",
    "text", "attachments", "objects", "alpha_order", "ped_refs", "audio", "present", "mouse",
)
STATES = ("missing", "installed", "used", "disabled", "waiting", "blocked", "external", "unavailable")
COMPLETION = ("complete", "focus_lost", "render_failed", "limit_reached", "mode_changed", "client_loaded", "window_state", "replay_boundary")
RECORD = struct.Struct(f"<q8I{len(METRICS)}q{len(EVENTS)}I{len(FEATURES)}B")
INPUT_HEADER = struct.Struct("<8s5Iq")
INPUT_EVENT = struct.Struct("<qIIIfIi7fi")
INPUT_STOP = ("complete", "unsupported_client", "hook_failed", "capacity", "thread_changed", "pool_changed")


def quantile(values, percentile):
    return values[max(0, math.ceil(len(values) * percentile / 100) - 1)]


def inspect_inputs(path):
    with path.open("rb") as stream:
        magic, version, record_size, count, reason, empty_pool, frequency = INPUT_HEADER.unpack(
            stream.read(INPUT_HEADER.size))
        if (magic != b"SAPINPUT" or version != 1 or record_size != INPUT_EVENT.size or count > 500000
                or reason >= len(INPUT_STOP) or empty_pool not in (0, 1) or frequency <= 0):
            raise ValueError(f"{path}: unsupported input header")
        if path.stat().st_size != INPUT_HEADER.size + count * INPUT_EVENT.size:
            raise ValueError(f"{path}: inconsistent input trace length")
        events = {"frame_clock": 0, "object_create": 0, "object_delete": 0}
        kinds = tuple(events)
        previous = -1
        pending = failed = nested = 0
        bad_values = 0
        for _ in range(count):
            tick, kind, _, depth, step, _, _, *fields = INPUT_EVENT.unpack(stream.read(INPUT_EVENT.size))
            if tick < previous or not 1 <= kind <= len(kinds):
                raise ValueError(f"{path}: invalid input order")
            previous = tick
            events[kinds[kind - 1]] += 1
            if not math.isfinite(step) or (kind == 2 and not all(math.isfinite(value) for value in fields[:-1])):
                bad_values += 1
            if kind in (2, 3):
                nested += depth != 0
                result = fields[-1]
                if result not in (-1, 0, 1):
                    raise ValueError(f"{path}: unexpected validation result")
                pending += result == -1
                failed += result == 0
    return {
        "schema_version": 1,
        "kind": "experimental_samp_r3_inputs",
        "trace": str(path.resolve()),
        "sha256": sha256_file(path),
        "completion": INPUT_STOP[reason],
        "empty_object_pool_verified": bool(empty_pool),
        "seconds": max(previous, 0) / frequency,
        "events": events,
        "missing_native_results": pending,
        "failed_native_calls": failed,
        "nested_object_calls": nested,
        "nonfinite_inputs": bad_values,
        "full_replay_ready": False,
        "replay_validated": False,
        "missing_inputs": ["initial_world", "local_controls", "remote_players", "vehicles", "object_updates",
                           "materials", "attachments", "text", "weather", "audio", "streaming", "mod_events"],
    }


def compare_input_results(baseline, candidate):
    a_report, b_report = inspect_inputs(baseline), inspect_inputs(candidate)
    result = {
        "schema_version": 1,
        "kind": "experimental_object_validation",
        "baseline": a_report,
        "candidate": b_report,
        "replay_validated": False,
        "full_replay_ready": False,
        "passed": False,
    }
    valid = all(r["completion"] == "complete" and r["empty_object_pool_verified"]
                and not r["missing_native_results"] and not r["nonfinite_inputs"]
                and r["events"]["object_create"] + r["events"]["object_delete"] > 0
                for r in (a_report, b_report))
    if not valid:
        return {**result, "reason": "unqualified_input_trace"}
    with baseline.open("rb") as a, candidate.open("rb") as b:
        a.seek(INPUT_HEADER.size)
        b.seek(INPUT_HEADER.size)
        index = 0
        while True:
            left, right = a.read(INPUT_EVENT.size), b.read(INPUT_EVENT.size)
            if not left and not right:
                return {**result, "passed": True, "reason": "experimental_object_results_match"}
            if not left or not right:
                return {**result, "reason": "event_count_mismatch", "first_difference": index}
            # Wall-clock QPC timestamps and observed native results are
            # deliberately separate from the captured semantic arguments.
            if left[8:-4] != right[8:-4]:
                return {**result, "reason": "recorded_inputs_differ", "first_difference": index}
            if left[-4:] != right[-4:]:
                return {**result, "reason": "native_result_differs", "first_difference": index,
                        "baseline_result": struct.unpack("<i", left[-4:])[0],
                        "candidate_result": struct.unpack("<i", right[-4:])[0]}
            index += 1


def summarize(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        raw_header = stream.read(HEADER.size)
        digest.update(raw_header)
        if len(raw_header) != HEADER.size:
            raise ValueError(f"{path}: truncated header")
        magic, version, record_size, count, mode, completion, detailed, frequency, warmup, shows = HEADER.unpack(raw_header)
        if (magic != b"SAPBENCH" or version not in (1, 2, 3) or record_size != RECORD.size + (128 if version == 3 else 0)
                or count > 250000 or mode not in (1, 2, 3, 4, 5) or completion >= len(COMPLETION)
                or detailed not in (0, 1) or frequency <= 0):
            raise ValueError(f"{path}: unsupported trace header")
        if path.stat().st_size != HEADER.size + count * record_size:
            raise ValueError(f"{path}: inconsistent file length")
        camera = hashlib.sha256()
        timings = []
        metric_totals = [0] * len(METRICS)
        event_totals = [0] * len(EVENTS)
        feature_states = [set() for _ in FEATURES]
        path_frames = [0] * 9
        nearby_total = distant_total = actual_shows = 0
        setting = None
        for _ in range(count):
            raw = stream.read(RECORD.size)
            digest.update(raw)
            if version == 3:
                matrices = stream.read(128)
                digest.update(matrices)
                # Signed zero can differ after camera orthonormalization.
                values32 = struct.unpack('<32f', matrices)
                if not all(map(math.isfinite, values32)):
                    raise ValueError(f"{path}: nonfinite camera transform")
                camera.update(struct.pack('<32f', *(x or 0.0 for x in values32)))
            values = RECORD.unpack(raw)
            ticks, width, height, enabled, nearby, distant, paths, success, failure = values[:9]
            if ticks <= 0 or not width or not height or enabled not in (0, 1) or not success or failure:
                raise ValueError(f"{path}: invalid frame")
            current_setting = (width, height, enabled)
            if setting is not None and current_setting != setting:
                raise ValueError(f"{path}: settings changed during trace")
            setting = current_setting
            timings.append(ticks)
            nearby_total += nearby
            distant_total += distant
            actual_shows += success
            for i in range(len(path_frames)):
                path_frames[i] += bool(paths & (1 << i))
            offset = 9
            for i in range(len(METRICS)):
                metric_totals[i] += values[offset + i]
            offset += len(METRICS)
            for i in range(len(EVENTS)):
                event_totals[i] += values[offset + i]
            offset += len(EVENTS)
            for i, state in enumerate(values[offset:]):
                if state >= len(STATES):
                    raise ValueError(f"{path}: invalid feature state")
                feature_states[i].add(STATES[state])
    if actual_shows != shows:
        raise ValueError(f"{path}: inconsistent raster count")
    result = {
        "schema_version": 1,
        "camera_sha256": camera.hexdigest() if version == 3 else None,
        "render_contract_verified": version == 3 and mode in (4, 5) and completion == 0 and count > 0,
        "trace": str(path.resolve()),
        "sha256": digest.hexdigest(),
        "kind": "live_observation" if mode == 1 else "runtime_probe" if mode < 4 else "replay_measurement",
        "window_mode": ("normal", "private_desktop", "hidden_window", "private_desktop", "hidden_window")[mode - 1],
        "completion": COMPLETION[completion],
        "replay_validated": False,
        "frame_count": count,
        "warmup_frames": warmup,
        "successful_show_raster_calls": shows,
        "frequency_hz": frequency,
        "detailed": bool(detailed),
        "features": {name: sorted(states) for name, states in zip(FEATURES, feature_states)},
        "events": dict(zip(EVENTS, event_totals)),
    }
    if not timings:
        result["statistics"] = None
        return result
    timings.sort()
    slowest = timings[-math.ceil(count / 100):]
    seconds = sum(timings) / frequency
    ms = 1000 / frequency
    result.update({
        "resolution": list(setting[:2]),
        "sap_enabled": bool(setting[2]),
        "nearby_mean": nearby_total / count,
        "lod_mean": distant_total / count,
        "selector_path_frames": path_frames,
        "statistics": {
            "seconds": seconds,
            "fps": count / seconds,
            "low_1_fps": frequency * len(slowest) / sum(slowest),
            "mean_ms": seconds * 1000 / count,
            "p50_ms": quantile(timings, 50) * ms,
            "p95_ms": quantile(timings, 95) * ms,
            "p99_ms": quantile(timings, 99) * ms,
            "max_ms": timings[-1] * ms,
            "over_8ms": sum(t * ms > 8 for t in timings),
            "over_33ms": sum(t * ms > 33 for t in timings),
        },
        "inclusive_cpu_us_per_frame": {
            name: metric_totals[i] * 1_000_000 / frequency / count
            for i, name in enumerate(METRICS[:13])
        } if detailed else None,
        "profile_counters": dict(zip(METRICS[13:], metric_totals[13:])) if detailed else None,
    })
    return result


def compare_observations(baseline, candidate):
    pairs = [([summarize(path) for path in paths]) for paths in (baseline, candidate)]
    reports = pairs[0] + pairs[1]
    if any(report["completion"] != "complete" or report["statistics"] is None for report in reports):
        raise ValueError("all observations must be complete")
    if any(r["kind"] == "replay_measurement" and not r["render_contract_verified"] for r in reports):
        raise ValueError("unverified replay backbuffer or viewport")
    settings = {(r["kind"], r["window_mode"], tuple(r["resolution"]), r["detailed"],
                 r["warmup_frames"], r["frame_count"], r["successful_show_raster_calls"], r["camera_sha256"]) for r in reports}
    if len(settings) != 1:
        raise ValueError("incompatible camera, mode, resolution, instrumentation, warmup, frame or submission count")
    if reports[0]["kind"] == "replay_measurement":
        # Identical camera matrices do not guarantee equivalent streaming.
        # Check each list independently so LOD changes cannot hide behind
        # a stable total. Allow one entity of rounding in sparse scenes.
        for key in ("nearby_mean", "lod_mean"):
            values = [report[key] for report in reports]
            if max(values) - min(values) > max(1.0, 0.1 * max(values)):
                raise ValueError(f"incompatible visible workload ({key})")
    metrics = {}
    for metric in ("fps", "low_1_fps", "mean_ms", "p50_ms", "p95_ms", "p99_ms"):
        a, b = ([r["statistics"][metric] for r in side] for side in pairs)
        reference, changed = statistics.median(a), statistics.median(b)
        metrics[metric] = {
            "baseline_median": reference,
            "candidate_median": changed,
            "delta_percent": (changed / reference - 1) * 100,
            "baseline_range": [min(a), max(a)],
            "candidate_range": [min(b), max(b)],
        }
    return {
        "schema_version": 1,
        "kind": "diagnostic_comparison",
        "replay_validated": False,
        "verdict": "unqualified_workload",
        "metrics": metrics,
        "baseline": pairs[0],
        "candidate": pairs[1],
    }


def desktop_probe(executable, backend, mode, directory):
    executable = executable.resolve(strict=True)
    backend_path = backend if backend == "native" else str(Path(backend).resolve(strict=True))
    directory = directory.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    output = directory / "gpu.json"
    command = [str(executable)]
    if mode == "hidden":
        command.append("--hidden")
    elif mode == "appcontainer":
        command.append("--sandbox")
    command.extend([backend_path, str(output)])
    with (directory / "probe.log").open("xb") as log:
        completed = subprocess.run(command, cwd=directory, stdout=log, stderr=subprocess.STDOUT,
                                   timeout=40, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if output.is_file():
        report = json.loads(output.read_text(encoding="utf-8"))
    else:
        report = {"kind": "desktop_gpu_probe", "passed": False, "phase": "launcher"}
    report["backend"] = backend_path
    report["mode"] = mode
    report["exit_code"] = completed.returncode
    report["log"] = str(directory / "probe.log")
    snapshot = directory / "gpu.json.bmp"
    report["snapshot"] = str(snapshot) if snapshot.is_file() else None
    report["passed"] = bool(report.get("passed")) and completed.returncode == 0
    report["replay_validated"] = False
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    identify_command = commands.add_parser("identify", help="check the on-disk GTA and SA-MP compatibility contracts")
    identify_command.add_argument("game_root", type=Path)
    identify_command.add_argument("--output", type=Path)
    manifest = commands.add_parser("fingerprint", help="hash game modules, configuration and asset files")
    manifest.add_argument("game_root", type=Path)
    manifest.add_argument("--output", type=Path, required=True)
    stage = commands.add_parser("stage-boot", help="copy a standalone GTA installation for isolated boot checks")
    stage.add_argument("game_root", type=Path)
    stage.add_argument("--asi", type=Path, required=True)
    stage.add_argument("--ini", type=Path, required=True)
    stage.add_argument("--backend", required=True)
    stage.add_argument("--directory", type=Path, required=True)
    stage.add_argument("--output", type=Path)
    gpu = commands.add_parser("probe-desktop", help="qualify D3D9 rendering without a visible window")
    gpu.add_argument("--executable", type=Path, required=True)
    gpu.add_argument("--backend", required=True, help="native or an absolute path to the 32-bit DXVK d3d9.dll")
    gpu.add_argument("--mode", choices=("private", "hidden", "appcontainer"), default="private")
    gpu.add_argument("--directory", type=Path, required=True)
    gpu.add_argument("--output", type=Path)
    inspect = commands.add_parser("inspect", help="inspect a complete or interrupted binary observation")
    inspect.add_argument("trace", type=Path)
    inspect.add_argument("--output", type=Path)
    inputs = commands.add_parser("inspect-inputs", help="inspect the experimental R3 object input journal")
    inputs.add_argument("trace", type=Path)
    inputs.add_argument("--output", type=Path)
    session = commands.add_parser("inspect-session", help="validate and merge native and semantic input timelines")
    session.add_argument("--native", type=Path, required=True)
    session.add_argument("--events", type=Path, required=True)
    session.add_argument("--output", type=Path)
    functional = commands.add_parser("compare-input-results", help="validate the experimental R3 object call results")
    functional.add_argument("--baseline", type=Path, required=True)
    functional.add_argument("--candidate", type=Path, required=True)
    functional.add_argument("--output", type=Path)
    images = commands.add_parser("compare-images", help="compare two validation BMP captures")
    images.add_argument("--baseline", type=Path, required=True)
    images.add_argument("--candidate", type=Path, required=True)
    images.add_argument("--channel-tolerance", type=int, default=0)
    images.add_argument("--max-changed-fraction", type=float, default=0)
    images.add_argument("--output", type=Path)
    compare = commands.add_parser("compare-observations", help="diagnostic comparison without replay qualification")
    compare.add_argument("--baseline", type=Path, nargs="+", required=True)
    compare.add_argument("--candidate", type=Path, nargs="+", required=True)
    compare.add_argument("--output", type=Path)
    record = commands.add_parser("prepare-record", help="stage a separate recording fixture and its process environment")
    replay = commands.add_parser("prepare-replay", help="stage a separate offline replay fixture and its process environment")
    for command in (record, replay):
        command.add_argument("game_root", type=Path)
        command.add_argument("--asi", type=Path, required=True)
        command.add_argument("--ini", type=Path, required=True)
        command.add_argument("--directory", type=Path, required=True)
        command.add_argument("--output", type=Path)
        command.add_argument("--full", action="store_true", help="stage selected installation's static third-party content")
    record.add_argument("--seconds", type=int, default=60)
    live = commands.add_parser("prepare-live-record", help="prepare one-shot deployment and restoration artifacts, without changing installed game")
    live.add_argument("game_root", type=Path)
    live.add_argument("--asi", type=Path, required=True)
    live.add_argument("--ini", type=Path, required=True)
    live.add_argument("--directory", type=Path, required=True)
    live.add_argument("--seconds", type=int, default=60)
    live.add_argument("--output", type=Path)
    apply_live = commands.add_parser("apply-live-record", help="apply an explicitly prepared one-shot recorder deployment")
    restore_live = commands.add_parser("restore-live-record", help="restore exact original files from the prepared backup")
    for command in (apply_live, restore_live):
        command.add_argument("manifest", type=Path, help="deployment-plan.json")
        command.add_argument("--output", type=Path)
    replay.add_argument("--recording", type=Path, required=True)
    replay.add_argument("--variant", choices=("A", "B"), required=True)
    replay.add_argument("--window", choices=("private", "hidden"), default="private")
    replay.add_argument("--warmup", type=int)
    replay.add_argument("--backend", choices=("recorded", "native"), default="recorded",
                        help="preserve recorded renderer chain or omit verified recorded DXVK only in the staged fixture")
    matrix = commands.add_parser("compare-matrix", help="compare matched Native and DXVK OFF/ON reports")
    matrix.add_argument("runs", type=Path, nargs="+", metavar="RUN")
    matrix.add_argument("--output", type=Path)
    replay_compare = commands.add_parser("compare-replays", help="qualify two A/B or four A/B/B/A replay runs and compare their frame timings")
    replay_compare.add_argument("runs", type=Path, nargs="+", metavar="RUN")
    replay_compare.add_argument("--output", type=Path)
    replay_compare.add_argument("--live-baseline-fps", type=float, help="optional measured live baseline FPS for ratio-based estimate")
    clip = commands.add_parser("clip-record", help="derive a shorter benchmark prefix from a complete measured recording")
    clip.add_argument("--recording", type=Path, required=True)
    clip.add_argument("--frames", type=int, required=True)
    clip.add_argument("--directory", type=Path, required=True)
    clip.add_argument("--output", type=Path)
    run = commands.add_parser("run-replay", help="execute a prepared replay in the private game launcher")
    run.add_argument("directory", type=Path)
    suite = commands.add_parser("run-suite", help="execute the prepared A/B or A/B/B/A replay sequence")
    suite.add_argument("runs", type=Path, nargs="+", metavar="RUN")
    suite.add_argument("--live-baseline-fps", type=float, help="optional measured live baseline FPS for ratio-based estimate")
    for command in (run, suite):
        command.add_argument("--executable", type=Path, required=True, help="private sapbench_game_probe.exe")
        command.add_argument("--timeout", type=int, default=1200)
        command.add_argument("--visual", action="store_true", help="also run a separate validation-only visual pass")
        command.add_argument("--output", type=Path)
    options = parser.parse_args(argv)
    try:
        if options.command == "identify":
            report = {"schema_version": 1, "kind": "disk_contracts", **identify(options.game_root)}
        elif options.command == "fingerprint":
            report = fingerprint(options.game_root)
        elif options.command == "stage-boot":
            report = stage_boot_fixture(options.game_root, options.asi, options.ini, options.backend, options.directory)
        elif options.command == "inspect":
            report = summarize(options.trace)
        elif options.command == "inspect-inputs":
            report = inspect_inputs(options.trace)
        elif options.command == "inspect-session":
            report = inspect_session(options.native, options.events)
        elif options.command == "compare-input-results":
            report = compare_input_results(options.baseline, options.candidate)
        elif options.command == "compare-images":
            report = compare_images(options.baseline, options.candidate, options.channel_tolerance,
                                    options.max_changed_fraction)
        elif options.command == "probe-desktop":
            report = desktop_probe(options.executable, options.backend, options.mode, options.directory)
        elif options.command == "prepare-record":
            report = prepare_record(options.game_root, options.asi, options.ini, options.directory, options.seconds, options.full)
        elif options.command == "prepare-live-record":
            report = prepare_live_record(options.game_root, options.asi, options.ini, options.directory, options.seconds)
        elif options.command in ("apply-live-record", "restore-live-record"):
            report = transact_live_record(options.manifest, restore=options.command == "restore-live-record")
        elif options.command == "prepare-replay":
            report = prepare_replay(options.recording, options.game_root, options.asi, options.ini, options.directory,
                                    options.variant, options.window, options.warmup, options.full, options.backend)
        elif options.command == "compare-matrix":
            report = compare_matrix(options.runs, summarize, compare_observations)
        elif options.command == "compare-replays":
            report = compare_replays(options.runs, summarize, compare_observations, options.live_baseline_fps)
        elif options.command == "clip-record":
            report = clip_record(options.recording, options.frames, options.directory)
        elif options.command == "run-replay":
            report = run_replay(options.directory, options.executable, options.timeout, summarize, options.visual)
        elif options.command == "run-suite":
            report = run_suite(options.runs, options.executable, options.timeout, summarize, compare_observations, options.visual, options.live_baseline_fps)
        else:
            report = compare_observations(options.baseline, options.candidate)
        encoded = json.dumps(report, indent=2, allow_nan=False) + "\n"
        if options.output:
            # Exclusive create preserves the previous result on a repeated command.
            with options.output.open("x", encoding="utf-8") as stream:
                stream.write(encoded)
        else:
            sys.stdout.write(encoded)
    except (OSError, ValueError, KeyError, TypeError, struct.error, subprocess.SubprocessError) as error:
        parser.exit(1, f"sapbench: {error}\n")
    if options.command in ("probe-desktop", "compare-images", "compare-input-results") and not report["passed"]:
        return 2
    if options.command == "inspect-session" and not report["approximate_capture_ready"]:
        return 2
    if options.command in ("compare-replays", "run-replay", "run-suite") and not (report.get("replay_validated") or report.get("comparison_qualified") or report.get("qualified") or (options.command == "run-replay" and report.get("diagnostic_complete"))):
        return 2
    if options.command in ("apply-live-record", "restore-live-record") and not report["passed"]:
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

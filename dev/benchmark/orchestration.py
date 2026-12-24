"""Prepare private session fixtures and qualify replay evidence conservatively."""

import json
import hashlib
import math
import os
import shutil
import struct
import subprocess
from datetime import datetime, timezone
from pathlib import Path

from environment import sha256_file
from fixture import MARKER, session_inventory, stage_session_fixture, stage_full_fixture, build_full_inventory, known_dxvk_wrapper, reparse
from session import inspect_session, native_records, semantic_records, inspect_inventory, inventory_snapshots
from visual import bitmap_layout, compare_images

RECORD_PLAN = 'record-plan.json'
REPLAY_PLAN = 'replay-plan.json'
RUNTIME_REPORT = 'runtime-verification.json'
RUN_REPORT = 'run-report.json'
CHECKPOINT_HEADER = struct.Struct('<8sIIII')
CHECKPOINT_RECORD = struct.Struct('<IIIIf')
WINDOW_MODES = {'private': 'private_desktop', 'hidden': 'hidden_window'}


def write_json(path, report):
    with path.open('x', encoding='utf-8') as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write('\n')


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def inspect_checkpoints(path, expected_count):
    with path.open('rb') as stream:
        magic, version, record_size, count, completion = CHECKPOINT_HEADER.unpack(stream.read(CHECKPOINT_HEADER.size))
        if (magic != b'SAPCHKP1' or version != 1 or record_size != CHECKPOINT_RECORD.size or completion != 0
                or not 0 < count <= 1000000 or (expected_count is not None and count != expected_count)
                or path.stat().st_size != CHECKPOINT_HEADER.size + count * record_size):
            raise ValueError('incomplete or inconsistent functional checkpoints')
        for _ in range(count):
            _, _, _, _, time_step = CHECKPOINT_RECORD.unpack(stream.read(record_size))
            if not math.isfinite(time_step):
                raise ValueError('nonfinite functional checkpoint')
    return {'sha256': sha256_file(path), 'count': count}


def checkpoint_diagnostic(path, count):
    try:
        return {'valid': True, **inspect_checkpoints(path, count)}
    except (OSError, ValueError, struct.error) as error:
        return {'valid': False, 'reason': str(error)}


def compare_checkpoints(reference, candidate):
    try:
        left, right = inspect_checkpoints(reference, None), inspect_checkpoints(candidate, None)
        differences = {name: 0 for name in ('frame', 'game_milliseconds', 'nearby', 'lods', 'time_step')}
        first_difference = None
        with reference.open('rb') as a, candidate.open('rb') as b:
            a.seek(CHECKPOINT_HEADER.size)
            b.seek(CHECKPOINT_HEADER.size)
            for index in range(min(left['count'], right['count'])):
                x = CHECKPOINT_RECORD.unpack(a.read(CHECKPOINT_RECORD.size))
                y = CHECKPOINT_RECORD.unpack(b.read(CHECKPOINT_RECORD.size))
                for name, av, bv in zip(differences, x, y):
                    if av != bv:
                        differences[name] += 1
                        if first_difference is None:
                            first_difference = index
        return {'available': True, 'match': left['sha256'] == right['sha256'],
                'reference_count': left['count'], 'candidate_count': right['count'],
                'first_difference': first_difference, 'different_checkpoint_fields': differences}
    except (OSError, ValueError, struct.error) as error:
        return {'available': False, 'reason': str(error)}


def compare_visual_files(reference, candidate):
    try:
        return {'available': True, **compare_images(reference, candidate, 0, 0)}
    except (OSError, ValueError, struct.error) as error:
        return {'available': False, 'reason': str(error)}


def validation_frame(recording):
    boundaries = {}
    for event in semantic_records(recording / 'events.sapevent'):
        if event.get(b'kind') in (b'measure_begin', b'measure_end'):
            boundaries[event[b'kind']] = event[b'stamp'][b'sequence']
    records = native_records(recording / 'native.sapctrl')
    next(records)
    frames = [frame for seq, frame, _, kind in records if kind == 1 and
              boundaries[b'measure_begin'] < seq < boundaries[b'measure_end']]
    if not frames:
        raise ValueError('capture has no measured visual checkpoint frame')
    return frames[len(frames) // 2]


def stage_matches(root, marker):
    entry = {'session_record_fixture': 'sapbench_record.lua', 'session_replay_fixture': 'sapbench_play.lua'}[marker['kind']]
    inventory = (build_full_inventory(root, [item['path'] for item in marker['dependency_files']])[0]
                 if 'dependency_files' in marker else session_inventory(root))
    return (read_json(root / MARKER) == marker
            and (not marker.get('backend_override') or (not (root / 'd3d9.dll').exists() and not reparse(root / 'd3d9.dll')))
            and inventory == marker['dependency_sha256']
            and sha256_file(root / marker.get('asi_file', 'SanAndreasPerformance.asi')) == marker['asi_sha256']
            and sha256_file(root / marker.get('ini_file', 'SanAndreasPerformance.ini')) == marker['ini_sha256']
            and sha256_file(root / 'moonloader' / entry) == marker['entry_sha256']
            and all(sha256_file(root / 'moonloader/lib' / name) == digest
                    for name, digest in marker['player_modules'].items()))


def full_coverage(marker):
    # Staging alone never certifies equivalence. Actual runner proof can only
    # qualify the explicitly inventoried selected static installation.
    return marker.get('coverage') == 'selected_static_installation' and bool(marker.get('dependency_files')) and isinstance(marker.get('exclusions'), list)


def game_dependency_sha256(marker, omit_recorded_dxvk=False):
    # Recorder and player implementations may evolve independently. Native
    # game/mod content must remain identical; compare private adapters within
    # the replay suite using the full fixture dependency hash.
    if 'dependency_files' not in marker:
        return marker['dependency_sha256']
    benchmark_helpers = {'moonloader/lib/sapbench_tape.lua', 'moonloader/lib/sapbench_events.lua'}
    if omit_recorded_dxvk:
        benchmark_helpers.add('d3d9.dll')
    dependencies = [item for item in marker['dependency_files'] if item['path'].replace('\\', '/').casefold() not in benchmark_helpers]
    return hashlib.sha256(json.dumps(dependencies, sort_keys=True).encode('utf-8')).hexdigest()


def native_backend_override(game_root, capture_marker):
    entries = [item for item in capture_marker.get('dependency_files', []) if item['path'].replace('\\', '/').casefold() == 'd3d9.dll']
    wrapper = game_root.resolve(strict=True) / 'd3d9.dll'
    if len(entries) != 1 or not known_dxvk_wrapper(wrapper) or sha256_file(wrapper) != entries[0]['sha256']:
        raise ValueError('native backend override requires the captured root d3d9.dll to be identified as the same DXVK image')
    return {'mode': 'native', 'omitted_file': 'd3d9.dll', 'recorded_identity': 'DXVK',
            'recorded_wrapper_sha256': entries[0]['sha256']}


def matching_game_dependencies(capture_marker, replay_marker, backend='recorded'):
    override = replay_marker.get('backend_override')
    if backend == 'recorded':
        return override is None and game_dependency_sha256(capture_marker) == game_dependency_sha256(replay_marker)
    if backend != 'native' or not override:
        return False
    recorded = [item['sha256'] for item in capture_marker.get('dependency_files', []) if item['path'].replace('\\', '/').casefold() == 'd3d9.dll']
    staged = [item for item in replay_marker.get('dependency_files', []) if item['path'].replace('\\', '/').casefold() == 'd3d9.dll']
    return bool(len(recorded) == 1 and not staged and override == {'mode': 'native', 'omitted_file': 'd3d9.dll',
                'recorded_identity': 'DXVK', 'recorded_wrapper_sha256': recorded[0]} and
                game_dependency_sha256(capture_marker, True) == game_dependency_sha256(replay_marker, True))


def coverage_report(marker):
    exclusions = marker.get('exclusions', marker.get('excluded', []))
    return {'coverage': marker.get('coverage', 'unknown'), 'excluded_categories': sorted({
        entry['reason'] if isinstance(entry, dict) else entry for entry in exclusions}),
        'exclusion_count': len(exclusions)}


def module_signatures(path, marker, root, sap_file, deployed_sap):
    """Bind observed game module paths to inventoried files, never infer loads from disk."""
    info = inspect_inventory(path)
    if not info['complete']:
        raise ValueError('runtime module inventory is incomplete')
    dependencies = {item['path'].replace('\\', '/').casefold(): item['sha256'] for item in marker['dependency_files']}
    exclusions = {item['path'].replace('\\', '/').casefold() for item in marker.get('exclusions', [])}
    stages, omitted = [], set()
    sap_file = sap_file.replace('\\', '/').casefold()
    for snapshot in inventory_snapshots(path):
        seen = {}
        renderer = []
        sap_count = 0
        for module in snapshot['modules']:
            location = module['location']
            relative = module['path'].replace('\\', '/').casefold()
            if not relative or Path(relative).is_absolute() or '..' in relative.split('/'):
                raise ValueError('invalid module identity in runtime inventory')
            if type(module.get('file_size')) is not int or module['file_size'] <= 0:
                raise ValueError('runtime module file metadata unavailable')
            if module.get('sap_module') is True:
                if location != 'game' or relative != sap_file or deployed_sap.stat().st_size != module['file_size']:
                    raise ValueError('observed SAP module does not match deployed identity')
                sap_count += 1
                identity, value = ('sap', 'private_module'), True
            elif location == 'game':
                if relative in exclusions or any(relative.startswith(excluded + '/') for excluded in exclusions):
                    omitted.add(relative)
                    continue
                if relative not in dependencies:
                    raise ValueError('observed game module missing from dependency inventory')
                actual = root / relative
                if actual.stat().st_size != module['file_size'] or sha256_file(actual) != dependencies[relative]:
                    raise ValueError('observed game module differs from dependency inventory')
                identity, value = (location, relative), dependencies[relative]
            elif location in ('windows', 'external'):
                identity = (location, relative, module.get('external_path_key'))
                value = (module['file_size'], module.get('last_write_filetime'))
            else:
                raise ValueError('unknown runtime module location')
            if identity in seen:
                raise ValueError('duplicate runtime module identity')
            seen[identity] = value
            if module.get('renderer_code_owner') is True:
                renderer.append(identity)
        if sap_count != 1:
            raise ValueError('exactly one observed SAP image required')
        stages.append((seen, renderer))
    return stages, sorted(omitted), info['sha256']


def verify_observed_modules(recording, replay, plan):
    try:
        capture_plan = read_json(recording / RECORD_PLAN)
        capture_marker = capture_plan['fixture_marker']
        source = Path(capture_plan['fixture'])
        if capture_plan['kind'] == 'live_record_plan':
            deployment = read_json(Path(capture_plan['deployment_plan']))
            capture_sap = deployment['installed_asi']
            deployed_sap = Path(capture_plan['deployment_root']) / capture_sap
            expected = next(item['deployment_sha256'] for item in deployment['entries'] if item['relative_path'] == capture_sap)
            if sha256_file(deployed_sap) != expected:
                raise ValueError('capture ASI artifact changed')
        else:
            capture_sap = capture_marker['asi_file']
            deployed_sap = source / capture_sap
        marker = plan['fixture_marker']
        root = Path(plan['fixture'])
        wanted, omitted_capture, capture_hash = module_signatures(recording / 'functional.sapchkp.runtime.jsonl',
                                                                  capture_marker, source, capture_sap, deployed_sap)
        actual, omitted_replay, replay_hash = module_signatures(replay / 'functional.sapchkp.runtime.jsonl',
                                                               marker, root, marker['asi_file'], root / marker['asi_file'])
        return {'runtime_modules_verified': all(a[0] == b[0] for a, b in zip(wanted, actual)),
                'renderer_owner_verified': all(bool(a[1]) and a[1] == b[1] for a, b in zip(wanted, actual)),
                'capture_inventory_sha256': capture_hash, 'replay_inventory_sha256': replay_hash,
                'excluded_loaded_capture_modules': omitted_capture, 'excluded_loaded_replay_modules': omitted_replay}
    except (OSError, ValueError, KeyError, TypeError, StopIteration) as error:
        return {'runtime_modules_verified': False, 'renderer_owner_verified': False, 'reason': str(error)}


def native_d3d9_loaded(directory):
    path = directory / 'functional.sapchkp.runtime.jsonl'
    if not inspect_inventory(path)['complete']:
        return False
    snapshots = inventory_snapshots(path)
    for snapshot in snapshots:
        d3d9 = [module for module in snapshot['modules'] if module.get('name', '').casefold() == 'd3d9.dll']
        system = [module for module in d3d9 if module.get('location') == 'windows' and
                  module.get('path', '').replace('\\', '/').casefold() in ('system32/d3d9.dll', 'syswow64/d3d9.dll')]
        if not system or any(module.get('location') != 'windows' for module in d3d9):
            return False
    return bool(snapshots)


def prepare_record(game_root, asi, ini, directory, seconds, full=False):
    if not 1 <= seconds <= 600:
        raise ValueError('recording duration must be from 1 to 600 seconds')
    directory = directory.resolve()
    fixture = directory / 'fixture'
    stage = stage_full_fixture if full else stage_session_fixture
    marker = stage(game_root, asi, ini, fixture, 'record')
    report = {
        'schema_version': 1,
        'kind': 'record_plan',
        'fixture': str(fixture),
        'fixture_marker': marker,
        'environment': {
            'SAP_BENCHMARK_NATIVE_TAPE': str(directory / 'native.sapctrl'),
            'SAP_BENCHMARK_SEMANTIC_TAPE': str(directory / 'events.sapevent'),
            'SAP_BENCHMARK_CHECKPOINTS': str(directory / 'functional.sapchkp'),
            'SAP_BENCHMARK_SECONDS': str(seconds),
        },
        'runtime_verified': False,
        'replay_validated': False,
    }
    write_json(directory / RECORD_PLAN, report)
    return report


def inspect_record(directory, verify_live=True):
    directory = directory.resolve(strict=True)
    plan = read_json(directory / RECORD_PLAN)
    root = directory / 'fixture'
    provenance = plan.get('derived_clip')
    if provenance:
        source_plan_path = Path(provenance['source_recording']) / RECORD_PLAN
        if sha256_file(source_plan_path) != provenance['source_record_plan_sha256']:
            raise ValueError('derived clip source record plan changed')
        source_plan = read_json(source_plan_path)
        if (source_plan.get('derived_clip') or source_plan['fixture_marker'] != plan['fixture_marker'] or
                source_plan['fixture'] != plan['fixture'] or source_plan['kind'] != plan['kind']):
            raise ValueError('derived clip source fixture identity changed')
        root = Path(source_plan['fixture'])
    if plan['kind'] == 'live_record_plan':
        marker = plan['fixture_marker']
        live = Path(plan['fixture'])
        if verify_live:
            source_paths = set(marker['source_static_files'])
            _, current = build_full_inventory(live, marker['source_static_files'])
            expected = [entry for entry in marker['dependency_files'] if entry['path'] in source_paths]
            if current != expected:
                previous = {entry['path']: entry['sha256'] for entry in expected}
                changed = [entry['path'] for entry in current if previous.get(entry['path']) != entry['sha256']]
                raise ValueError(f'selected installation static dependencies changed since recording preparation: {", ".join(changed[:8])}')
        for name in ('sapbench_tape.lua', 'sapbench_events.lua'):
            relative = f'moonloader/lib/{name}'
            expected_hash = next(entry['sha256'] for entry in marker['dependency_files'] if entry['path'] == relative)
            if sha256_file(Path(plan['deployment_root']) / relative) != expected_hash:
                raise ValueError('recording adapter changed since preparation')
    elif plan['kind'] != 'record_plan' or Path(plan['fixture']) != root or not stage_matches(root, plan['fixture_marker']):
        raise ValueError('recording fixture changed since staging')
    native = directory / 'native.sapctrl'
    semantic = directory / 'events.sapevent'
    report = inspect_session(native, semantic)
    if not report['approximate_capture_ready']:
        raise ValueError('capture contract failed')
    report['functional_checkpoints'] = checkpoint_diagnostic(directory / 'functional.sapchkp', report['clock_records'])
    if provenance:
        if (not report.get('derived_benchmark_clip') or report['measured_clock_records'] != provenance['measured_frames'] or
                report['native_tape_sha256'] != provenance['clip_native_sha256'] or report['event_tape_sha256'] != provenance['clip_semantic_sha256'] or
                report['functional_checkpoints'].get('sha256') != provenance['clip_checkpoint_sha256']):
            raise ValueError('derived clip artifacts changed')
        report['clip_provenance'] = provenance
    elif report.get('derived_benchmark_clip'):
        raise ValueError('derived clip requires original recording provenance')
    return plan, report


def replay_camera(value):
    if value:
        coords = [float(v) for v in value.split()]
        if (len(coords) != 6 or not all(math.isfinite(x) and abs(x) <= 5000 for x in coords)
                or math.dist(coords[:3], coords[3:]) < 1):
            raise ValueError('expected six finite camera coordinates with distinct eye and target')
    return value


def prepare_replay(recording, game_root, asi, ini, directory, variant, window, warmup, full=False, backend='recorded'):
    if warmup is not None and (warmup < 0 or warmup > 100000):
        raise ValueError('unsupported warmup frame count')
    recording = recording.resolve(strict=True)
    # The fresh full stage below hashes every selected static dependency and
    # compares it to this recorded inventory, avoiding a redundant live rehash.
    capture_plan, capture = inspect_record(recording, verify_live=False)
    if warmup is None:
        warmup = min(180, max(0, capture['measured_clock_records'] - 60))
    if warmup >= capture['measured_clock_records']:
        raise ValueError('warmup would consume the measured capture')
    directory = directory.resolve()
    fixture = directory / 'fixture'
    stage = stage_full_fixture if full or capture_plan['fixture_marker'].get('coverage') == 'selected_static_installation' else stage_session_fixture
    if backend == 'native':
        if stage is not stage_full_fixture:
            raise ValueError('native backend override requires the full recorded dependency inventory')
        override = native_backend_override(game_root, capture_plan['fixture_marker'])
        marker = stage(game_root, asi, ini, fixture, 'replay', backend_override=override)
    elif backend == 'recorded':
        marker = stage(game_root, asi, ini, fixture, 'replay')
    else:
        raise ValueError('unsupported replay backend')
    if not matching_game_dependencies(capture_plan['fixture_marker'], marker, backend):
        raise ValueError('replay fixture dependencies differ from recording')
    report = {
        'schema_version': 1,
        'kind': 'replay_plan',
        'fixture': str(fixture),
        'fixture_marker': marker,
        'recording': str(recording),
        'record_plan_sha256': sha256_file(recording / RECORD_PLAN),
        'capture': capture,
        'visual_frame': validation_frame(recording),
        'variant': variant,
        'backend': backend,
        'environment': {
            'SAP_BENCHMARK_MODE': 'replay',
            'SAP_BENCHMARK_TRUSTED_OFFLINE': '1',
            'SAP_BENCHMARK_WINDOW': window,
            'SAP_BENCHMARK_REPLAY_NATIVE_TAPE': str(recording / 'native.sapctrl'),
            'SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE': str(recording / 'events.sapevent'),
            'SAP_BENCHMARK_REPLAY_STATUS': str(directory / 'native-replay.json'),
            'SAP_BENCHMARK_CHECKPOINTS': str(directory / 'functional.sapchkp'),
            'SAP_BENCHMARK_OUTPUT': str(directory / 'observation.sapbench'),
            'SAP_BENCHMARK_SECONDS': capture_plan['environment']['SAP_BENCHMARK_SECONDS'],
            'SAP_BENCHMARK_WARMUP': str(warmup),
            'SAP_BENCHMARK_DETAILED': '1' if os.environ.get('SAP_BENCH_DETAIL') == '1' else '0',
        },
        'runtime_verified': False,
        'replay_validated': False,
    }
    camera = replay_camera(os.environ.get('SAP_BENCH_CAMERA', ''))
    if camera:
        report['environment']['SAP_BENCHMARK_CAMERA'] = camera
    write_json(directory / REPLAY_PLAN, report)
    return report


def replay_environment(directory, plan):
    recording = Path(plan['recording']).resolve(strict=True)
    capture_plan, capture = inspect_record(recording, verify_live=False)
    if (capture != plan['capture'] or sha256_file(recording / RECORD_PLAN) != plan['record_plan_sha256']
            or not matching_game_dependencies(capture_plan['fixture_marker'], plan['fixture_marker'], plan.get('backend', 'recorded'))):
        raise ValueError('recorded inputs or dependencies changed since staging')
    window = plan['environment']['SAP_BENCHMARK_WINDOW']
    if window not in WINDOW_MODES:
        raise ValueError('unsupported replay window mode')
    detail = plan['environment'].get('SAP_BENCHMARK_DETAILED')
    if detail not in ('0', '1'):
        raise ValueError('invalid detail mode')
    env = {
        'SAP_BENCHMARK_MODE': 'replay',
        'SAP_BENCHMARK_TRUSTED_OFFLINE': '1',
        'SAP_BENCHMARK_WINDOW': window,
        'SAP_BENCHMARK_REPLAY_NATIVE_TAPE': str(recording / 'native.sapctrl'),
        'SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE': str(recording / 'events.sapevent'),
        'SAP_BENCHMARK_REPLAY_STATUS': str(directory / 'native-replay.json'),
        'SAP_BENCHMARK_CHECKPOINTS': str(directory / 'functional.sapchkp'),
        'SAP_BENCHMARK_OUTPUT': str(directory / 'observation.sapbench'),
        'SAP_BENCHMARK_SECONDS': capture_plan['environment']['SAP_BENCHMARK_SECONDS'],
        'SAP_BENCHMARK_WARMUP': plan['environment']['SAP_BENCHMARK_WARMUP'],
        'SAP_BENCHMARK_DETAILED': detail,
    }
    if 'SAP_BENCHMARK_CAMERA' in plan['environment']:
        env['SAP_BENCHMARK_CAMERA'] = replay_camera(plan['environment']['SAP_BENCHMARK_CAMERA'])
    if plan['environment'] != env:
        raise ValueError('replay plan environment changed or unsupported window mode')
    if validation_frame(recording) != plan['visual_frame']:
        raise ValueError('visual checkpoint frame changed')
    return env


def launch_replay(executable, fixture, output, timeout, variables):
    env = {key: value for key, value in os.environ.items() if not key.upper().startswith('SAP_BENCHMARK_')}
    env.update(variables)
    window = variables['SAP_BENCHMARK_WINDOW']
    if window not in WINDOW_MODES:
        raise ValueError('unsupported replay window mode')
    switch = '--session-local-world' if window == 'private' else '--session-local-world-hidden'
    command = [str(executable), str(fixture), str(output), str(timeout), switch]
    started = datetime.now(timezone.utc).isoformat()
    with output.with_suffix('.log').open('xb') as log:
        process = subprocess.run(command, cwd=fixture, env=env, stdout=log, stderr=subprocess.STDOUT,
                                 timeout=timeout + 45, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    finished = datetime.now(timezone.utc).isoformat()
    boot = output / 'boot.json'
    return {'started_utc': started, 'finished_utc': finished, 'exit_code': process.returncode,
            'boot': read_json(boot) if boot.is_file() else None,
            'boot_report': str(boot) if boot.is_file() else None}


def collect_execution(directory, execution, summarize, capture, warmup, window, require_trace=True, detail=False):
    failures = []
    boot = execution['boot'] or {}
    native_path = directory / 'native-replay.json'
    observation_path = directory / 'observation.sapbench'
    checkpoints_path = directory / 'functional.sapchkp'
    launcher_trace = directory / 'launcher' / 'game.sapbench'
    if not observation_path.is_file() and launcher_trace.is_file():
        shutil.copyfile(launcher_trace, observation_path)
    status = read_json(native_path) if native_path.is_file() else None
    trace = summarize(observation_path) if observation_path.is_file() else None
    checkpoint = checkpoint_diagnostic(checkpoints_path, capture['clock_records'])
    window_verified = (boot.get('private_desktop') is True if window == 'private' else
                       boot.get('hidden_window') is True and boot.get('hidden_window_guard') is True and
                       boot.get('visible_private_windows') == 0)
    if (execution['exit_code'] != 0 or not window_verified or
            not all(boot.get(key) is True for key in ('launched', 'user_directory_redirected', 'job_assigned', 'session_private', 'offline_transport_ready', 'native_replay_complete', 'local_world', 'audio_mute_monitor_healthy')) or
            boot.get('foreground_owned') is not False or boot.get('overlapping_game_observed') is not False or
            boot.get('validation_only') != (not require_trace)):
        failures.append('game launcher did not verify controlled offline execution')
    if (not status or status.get('kind') != 'native_replay' or status.get('reason') != 'complete' or status.get('diagnostic_only') is not False or status.get('native_records_consumed') != capture['native_records']
            or status.get('last_sequence') != capture['last_native_sequence'] or status.get('network_transport_blocked') is not True
            or status.get('server_connection_observed') is not False):
        failures.append('native or semantic replay incomplete or transport unverified')
    if require_trace and (not trace or not trace.get('render_contract_verified') or trace['kind'] != 'replay_measurement' or trace['window_mode'] != WINDOW_MODES[window]
            or trace['completion'] != 'complete' or not trace['statistics'] or trace['detailed'] != detail
            or trace['warmup_frames'] != warmup or trace['frame_count'] + trace['warmup_frames'] != capture['measured_clock_records']):
        failures.append('measured replay frames incomplete or mismatched')
    return {**execution, 'native_status': status, 'observation': trace, 'functional_checkpoints': checkpoint,
            'functional_checkpoints_match_capture': checkpoint.get('valid') is True and checkpoint == capture['functional_checkpoints'],
            'failures': failures}


def run_replay(directory, executable, timeout, summarize, visual=False):
    directory = directory.resolve(strict=True)
    executable = executable.resolve(strict=True)
    if executable.name.casefold() != 'sapbench_game_probe.exe':
        raise ValueError('run-replay requires the private sapbench_game_probe.exe launcher')
    plan_file = directory / REPLAY_PLAN
    plan = read_json(plan_file)
    fixture = directory / 'fixture'
    if plan['kind'] != 'replay_plan' or Path(plan['fixture']) != fixture or not stage_matches(fixture, plan['fixture_marker']):
        raise ValueError('replay fixture changed since staging')
    if not 1 <= timeout <= 1800:
        raise ValueError('unsupported game timeout')
    variables = replay_environment(directory, plan)
    paths = ('launcher', 'launcher.log', 'visual', RUN_REPORT, RUNTIME_REPORT, 'native-replay.json', 'observation.sapbench', 'functional.sapchkp')
    if any((directory / path).exists() for path in paths):
        raise ValueError('run directory already contains execution output')
    execution = launch_replay(executable, fixture, directory / 'launcher', timeout, variables)
    window = variables['SAP_BENCHMARK_WINDOW']
    measured = collect_execution(directory, execution, summarize, plan['capture'], int(variables['SAP_BENCHMARK_WARMUP']), window, detail=variables['SAP_BENCHMARK_DETAILED'] == '1')
    report = {'schema_version': 1, 'kind': 'replay_run', 'directory': str(directory), 'measured': measured,
              'replay_validated': False, 'qualified': False, 'failures': list(measured['failures']),
              'diagnostic_limitations': [], 'selected_coverage': coverage_report(plan['fixture_marker']),
              'capture_fidelity': plan['capture']['capture_fidelity'], 'visual_diagnostic_requested': visual}
    report['backend'] = plan.get('backend', 'recorded')
    report['backend_override'] = plan['fixture_marker'].get('backend_override')
    if report['backend'] == 'native':
        report['native_d3d9_loaded'] = native_d3d9_loaded(directory)
        if not report['native_d3d9_loaded']:
            report['failures'].append('system D3D9 observed module evidence missing or conflicting')
    report['runtime_inventory'] = verify_observed_modules(Path(plan['recording']), directory, plan)
    if visual and not measured['failures']:
        try:
            visual_root = directory / 'visual'
            visual_root.mkdir()
            bitmap = visual_root / 'checkpoint.bmp'
            visual_variables = {**variables, 'SAP_BENCHMARK_REPLAY_STATUS': str(visual_root / 'native-replay.json'),
                                'SAP_BENCHMARK_CHECKPOINTS': str(visual_root / 'functional.sapchkp'),
                                'SAP_BENCHMARK_OUTPUT': str(visual_root / 'observation.sapbench'),
                                'SAP_BENCHMARK_SNAPSHOT_OUTPUT': str(bitmap),
                                'SAP_BENCHMARK_SNAPSHOT_FRAME': str(plan['visual_frame']),
                                'SAP_BENCHMARK_VALIDATION': '1'}
            image_execution = launch_replay(executable, fixture, visual_root / 'launcher', timeout, visual_variables)
            visual = collect_execution(visual_root, image_execution, summarize, plan['capture'], int(variables['SAP_BENCHMARK_WARMUP']), window, require_trace=False)
            image_report_file = bitmap.with_suffix('.bmp.json')
            snapshot = read_json(image_report_file) if image_report_file.is_file() else None
            report['visual'] = {**visual, 'snapshot': snapshot}
            image_valid = snapshot and snapshot.get('success') is True and snapshot.get('game_frame') == plan['visual_frame'] and bitmap.is_file()
            if image_valid:
                with bitmap.open('rb') as stream:
                    bitmap_layout(stream, bitmap)
                report['visual']['sha256'] = sha256_file(bitmap)
            if visual['failures'] or not image_valid:
                report['diagnostic_limitations'].append('validation-only replay or visual checkpoint failed')
        except (OSError, ValueError, TypeError, KeyError, struct.error, subprocess.SubprocessError) as error:
            report['visual'] = {'error': str(error)}
            report['diagnostic_limitations'].append('validation-only replay or visual checkpoint failed')
    elif not visual:
        report['diagnostic_limitations'].append('separate visual validation was not requested')
    recording_plan = read_json(Path(plan['recording']) / RECORD_PLAN)
    report['capture_coverage'] = coverage_report(recording_plan['fixture_marker'])
    if not full_coverage(plan['fixture_marker']) or not full_coverage(recording_plan['fixture_marker']):
        report['failures'].append('minimal fixture excludes selected installation mods')
    marker = plan['fixture_marker']
    boot = measured['boot'] or {}
    verification_fields = ('asset_overrides_verified', 'renderer_chain_verified', 'activation_verified')
    inventory = report['runtime_inventory']
    if not inventory['runtime_modules_verified'] or not inventory['renderer_owner_verified']:
        report['diagnostic_limitations'].append('actual loaded module inventory or observed renderer owner differs')
    if (any(boot.get(key) is not True for key in verification_fields) or
            any(boot.get(key) != marker[key] for key in ('dependency_sha256', 'asi_sha256', 'ini_sha256'))):
        report['diagnostic_limitations'].append('full asset overrides, renderer chain or activation equivalence unverified')
    if not measured['functional_checkpoints_match_capture']:
        report['diagnostic_limitations'].append('functional checkpoints differ from live capture or are unavailable')
    if variables['SAP_BENCHMARK_DETAILED'] == '1':
        report['diagnostic_complete'] = not report['failures']
        report['qualification'] = 'diagnostic_only'
    elif not report['failures']:
        status = measured['native_status']
        trace = measured['observation']
        verification = {
            'schema_version': 2,
            'kind': 'runner_verification',
            'qualification': 'approximate_gameplay',
            'replay_plan_sha256': sha256_file(plan_file),
            'native_status_sha256': sha256_file(directory / 'native-replay.json'),
            'observation_sha256': trace['sha256'],
            'dependency_sha256': marker['dependency_sha256'],
            'asi_sha256': marker['asi_sha256'],
            'ini_sha256': marker['ini_sha256'],
            'launcher_report_sha256': sha256_file(directory / 'launcher' / 'boot.json'),
            'window_mode': trace['window_mode'],
            'exit_code': measured['exit_code'],
            'isolation_mode': 'trusted_local_offline',
            'network_transport_blocked': status['network_transport_blocked'],
            'server_connection_observed': status['server_connection_observed'],
            'window_state_verified': True,
            'semantic_delivery_verified': True,
            'started_utc': execution['started_utc'],
            'finished_utc': execution['finished_utc'],
        }
        if 'backend' in plan:
            verification['backend'] = plan['backend']
            verification['backend_override'] = marker.get('backend_override')
        write_json(directory / RUNTIME_REPORT, verification)
        report['qualified'] = True
        report['qualification'] = 'approximate_gameplay'
    write_json(directory / RUN_REPORT, report)
    return report


def suite_variant_order(directories):
    if len(directories) not in (2, 4) or len(set(directory.resolve() for directory in directories)) != len(directories):
        raise ValueError('provide two distinct A/B or four distinct A/B/B/A replay directories')
    return ['A', 'B'] if len(directories) == 2 else ['A', 'B', 'B', 'A']


def run_suite(directories, executable, timeout, summarize, compare_observations, visual=False, live_baseline_fps=None):
    if live_baseline_fps is not None and (not math.isfinite(live_baseline_fps) or live_baseline_fps <= 0):
        raise ValueError('live baseline FPS must be a positive finite calibrated value')
    expected_order = suite_variant_order(directories)
    plans = [read_json(directory / REPLAY_PLAN) for directory in directories]
    if [plan['variant'] for plan in plans] != expected_order:
        raise ValueError('replay run order must be A/B or A/B/B/A')
    first = plans[0]
    if any(plan['capture'] != first['capture'] or plan['visual_frame'] != first['visual_frame'] or
           plan['fixture_marker']['dependency_sha256'] != first['fixture_marker']['dependency_sha256'] or
           plan['environment']['SAP_BENCHMARK_WARMUP'] != first['environment']['SAP_BENCHMARK_WARMUP'] or
           plan['environment']['SAP_BENCHMARK_WINDOW'] != first['environment']['SAP_BENCHMARK_WINDOW'] or
           plan.get('backend', 'recorded') != first.get('backend', 'recorded') for plan in plans):
        raise ValueError('suite uses different replay inputs, dependencies, warmup or window mode')
    for i, j in (((0, 3), (1, 2)) if len(directories) == 4 else ()):
        if any(plans[i]['fixture_marker'][key] != plans[j]['fixture_marker'][key] for key in ('asi_sha256', 'ini_sha256', 'entry_sha256', 'player_modules')):
            raise ValueError('suite variant changed between repeated runs')
    runs = [run_replay(directory, executable, timeout, summarize, visual) for directory in directories]
    return {**compare_replays(directories, summarize, compare_observations, live_baseline_fps), 'executions': runs}


def inspect_run(directory, summarize):
    directory = directory.resolve(strict=True)
    plan_file = directory / REPLAY_PLAN
    plan = read_json(plan_file)
    fixture = directory / 'fixture'
    if plan['kind'] != 'replay_plan' or Path(plan['fixture']) != fixture or not stage_matches(fixture, plan['fixture_marker']):
        raise ValueError('replay fixture changed since staging')
    capture_plan, capture = inspect_record(Path(plan['recording']), verify_live=False)
    if (capture != plan['capture'] or plan['record_plan_sha256'] != sha256_file(Path(plan['recording']) / RECORD_PLAN)
            or not matching_game_dependencies(capture_plan['fixture_marker'], plan['fixture_marker'], plan.get('backend', 'recorded'))):
        raise ValueError('recorded inputs or dependencies changed since staging')
    status_file = directory / 'native-replay.json'
    trace_file = directory / 'observation.sapbench'
    verification_file = directory / RUNTIME_REPORT
    boot_path = directory / 'launcher' / 'boot.json'
    execution_path = directory / RUN_REPORT
    if not all(path.is_file() for path in (status_file, trace_file, verification_file)):
        return {'qualified': False, 'reason': 'missing_runtime_evidence', 'directory': str(directory)}
    if not full_coverage(plan['fixture_marker']) or not full_coverage(capture_plan['fixture_marker']):
        return {'qualified': False, 'reason': 'minimal_fixture_excludes_selected_installation_mods', 'directory': str(directory)}
    if not boot_path.is_file() or not execution_path.is_file():
        return {'qualified': False, 'reason': 'missing_launcher_execution_evidence', 'directory': str(directory)}
    if not capture['approximate_capture_ready']:
        return {'qualified': False, 'reason': 'incomplete_capture', 'directory': str(directory)}
    trace = summarize(trace_file)
    boot = read_json(boot_path)
    actual = read_json(execution_path)
    measured = actual.get('measured', {})
    verification = read_json(verification_file)
    marker = plan['fixture_marker']
    window = plan['environment']['SAP_BENCHMARK_WINDOW']
    expected = {
        'schema_version': 2,
        'kind': 'runner_verification',
        'qualification': 'approximate_gameplay',
        'replay_plan_sha256': sha256_file(plan_file),
        'native_status_sha256': sha256_file(status_file),
        'observation_sha256': trace['sha256'],
        'dependency_sha256': marker['dependency_sha256'],
        'asi_sha256': marker['asi_sha256'],
        'ini_sha256': marker['ini_sha256'],
        'launcher_report_sha256': sha256_file(boot_path),
        'window_mode': WINDOW_MODES[window],
        'exit_code': 0,
        'isolation_mode': 'trusted_local_offline',
        'network_transport_blocked': True,
        'server_connection_observed': False,
        'window_state_verified': True,
        'semantic_delivery_verified': True,
    }
    if 'backend' in plan:
        expected['backend'] = plan['backend']
        expected['backend_override'] = marker.get('backend_override')
    if plan.get('backend') == 'native' and not native_d3d9_loaded(directory):
        return {'qualified': False, 'reason': 'system_d3d9_loaded_evidence_missing_or_conflicting', 'directory': str(directory)}
    if any(type(verification.get(key)) is not type(value) or verification[key] != value for key, value in expected.items()):
        return {'qualified': False, 'reason': 'runtime_verification_mismatch', 'directory': str(directory)}
    if measured.get('boot') != boot or measured.get('exit_code') != 0:
        return {'qualified': False, 'reason': 'launcher_execution_evidence_mismatch', 'directory': str(directory)}
    measured = collect_execution(directory, measured, summarize, capture,
                                 int(plan['environment']['SAP_BENCHMARK_WARMUP']), window)
    if measured['failures']:
        return {'qualified': False, 'reason': 'incomplete_measured_execution', 'failures': measured['failures'], 'directory': str(directory)}
    try:
        started = datetime.fromisoformat(verification['started_utc'])
        finished = datetime.fromisoformat(verification['finished_utc'])
        ordered = started.tzinfo is not None and finished.tzinfo is not None and started < finished
    except (ValueError, KeyError, TypeError):
        ordered = False
    if not ordered or measured.get('started_utc') != verification['started_utc'] or measured.get('finished_utc') != verification['finished_utc']:
        return {'qualified': False, 'reason': 'missing_execution_order_evidence', 'directory': str(directory)}
    return {'qualified': True, 'qualification': 'approximate_gameplay', 'directory': str(directory), 'plan': plan,
            'trace': trace, 'verification': verification,
            'functional_checkpoints': measured['functional_checkpoints'],
            'functional_checkpoints_match_capture': measured['functional_checkpoints_match_capture'],
            'runtime_inventory': actual.get('runtime_inventory'), 'visual': actual.get('visual'),
            'diagnostic_limitations': actual.get('diagnostic_limitations', []),
            'selected_coverage': coverage_report(marker), 'capture_coverage': coverage_report(capture_plan['fixture_marker'])}


def compare_replays(directories, summarize, compare_observations, live_baseline_fps=None):
    if live_baseline_fps is not None and (not math.isfinite(live_baseline_fps) or live_baseline_fps <= 0):
        raise ValueError('live baseline FPS must be a positive finite calibrated value')
    expected_order = suite_variant_order(directories)
    runs = [inspect_run(path, summarize) for path in directories]
    report = {'schema_version': 1, 'kind': 'replay_comparison', 'replay_validated': False,
              'comparison_qualified': False, 'verdict': 'unqualified_workload', 'runs': runs,
              'sample_counts': {'baseline': 0, 'candidate': 0}, 'requested_order': expected_order}
    report['sample_counts'] = {name: sum(run['qualified'] and variant == letter for run, variant in zip(runs, expected_order))
                               for name, letter in (('baseline', 'A'), ('candidate', 'B'))}
    if not all(run['qualified'] for run in runs):
        return report
    plans = [run['plan'] for run in runs]
    if [plan['variant'] for plan in plans] != expected_order:
        raise ValueError('replay run order must be A/B or A/B/B/A')
    verification = [run['verification'] for run in runs]
    if any(datetime.fromisoformat(left['finished_utc']) > datetime.fromisoformat(right['started_utc'])
           for left, right in zip(verification, verification[1:])):
        raise ValueError('replay executions are out of requested order or overlap')
    first = plans[0]
    if any(plan['capture'] != first['capture'] or plan['fixture_marker']['dependency_sha256'] != first['fixture_marker']['dependency_sha256']
           or plan.get('backend', 'recorded') != first.get('backend', 'recorded') for plan in plans):
        raise ValueError('replays use different input tapes or dependencies')
    if any(plan['fixture_marker']['player_modules'] != first['fixture_marker']['player_modules'] or
           plan['fixture_marker']['entry_sha256'] != first['fixture_marker']['entry_sha256'] or
           plan['environment']['SAP_BENCHMARK_WARMUP'] != first['environment']['SAP_BENCHMARK_WARMUP']
           for plan in plans):
        raise ValueError('replay adapter or warmup differs across runs')
    for i, j in (((0, 3), (1, 2)) if len(directories) == 4 else ()):
        if any(plans[i]['fixture_marker'][key] != plans[j]['fixture_marker'][key] for key in ('asi_sha256', 'ini_sha256', 'entry_sha256')):
            raise ValueError('variant changed between repeated runs')
        if runs[i]['trace']['sap_enabled'] != runs[j]['trace']['sap_enabled']:
            raise ValueError('SAP mode changed between repeated runs')
    observations = [path.resolve() / 'observation.sapbench' for path in directories]
    comparison = compare_observations([path for path, variant in zip(observations, expected_order) if variant == 'A'],
                                      [path for path, variant in zip(observations, expected_order) if variant == 'B'])
    pairs = [(0, 1, 'A_vs_B')]
    if len(directories) == 4:
        pairs.extend(((0, 3, 'A_repeat'), (1, 2, 'B_repeat')))
    diagnostics = {name: {'functional': compare_checkpoints(directories[a] / 'functional.sapchkp', directories[b] / 'functional.sapchkp'),
                          'visual': compare_visual_files(directories[a] / 'visual/checkpoint.bmp', directories[b] / 'visual/checkpoint.bmp')}
                   for a, b, name in pairs}
    if any(not item['functional'].get('match') for item in diagnostics.values()):
        return {**report, 'verdict': 'functional_workload_mismatch', 'checkpoint_and_visual_diagnostics': diagnostics}
    if any(run.get('visual') for run in runs) and any(not item['visual'].get('passed') for item in diagnostics.values()):
        return {**report, 'verdict': 'visual_mismatch', 'checkpoint_and_visual_diagnostics': diagnostics}
    qualified = {**report, 'comparison_qualified': True, 'qualification': 'approximate_gameplay',
            'verdict': 'qualified_approximate_gameplay_comparison', 'metrics': comparison['metrics'],
            'repeated_measurements': len(directories) == 4, 'checkpoint_and_visual_diagnostics': diagnostics}
    qualified['backend'] = first.get('backend', 'recorded')
    qualified['backend_override'] = first['fixture_marker'].get('backend_override')
    if live_baseline_fps is not None:
        fps = comparison['metrics']['fps']
        ratio = fps['candidate_median'] / fps['baseline_median']
        qualified['calibrated_live_fps_estimate'] = {'kind': 'ratio_based_estimate', 'supplied_live_baseline_fps': live_baseline_fps,
            'observed_replay_fps_ratio': ratio, 'estimated_live_candidate_fps': live_baseline_fps * ratio,
            'absolute_live_fps_verified': False, 'limitation': 'Assumes measured replay ratio transfers to the calibrated live workload.'}
    return qualified


def compare_matrix(directories, summarize, compare_observations):
    """Match archived qualified runs, including runs whose large assets were recycled."""
    groups = {(backend, variant): [] for backend in ('native', 'recorded') for variant in ('A', 'B')}
    reference = recorded = checkpoint = None
    configs = {}
    images = {}
    visual_groups = set()
    intervals = []
    for directory in directories:
        plan = read_json(directory / REPLAY_PLAN)
        run = read_json(directory / RUN_REPORT)
        proof = read_json(directory / RUNTIME_REPORT)
        marker = plan['fixture_marker']
        backend, variant = plan['backend'], plan['variant']
        path = directory / 'observation.sapbench'
        trace = summarize(path)
        if (not run['qualified'] or run['failures'] or not full_coverage(marker)
                or not trace['render_contract_verified']
                or proof['replay_plan_sha256'] != sha256_file(directory / REPLAY_PLAN)
                or proof['observation_sha256'] != trace['sha256']
                or proof['launcher_report_sha256'] != sha256_file(directory / 'launcher/boot.json')
                or proof['native_status_sha256'] != sha256_file(directory / 'native-replay.json')
                or proof['backend'] != backend or proof['exit_code'] != 0
                or trace['sap_enabled'] != (variant == 'B') or trace['detailed']
                or trace['kind'] != 'replay_measurement' or trace['resolution'] != [2560, 1440]
                or trace['warmup_frames'] + trace['frame_count'] != plan['capture']['measured_clock_records']):
            raise ValueError('incomplete or inconsistent matrix evidence')
        current = inspect_checkpoints(directory / 'functional.sapchkp', plan['capture']['clock_records'])
        if checkpoint is None:
            checkpoint = current
        if checkpoint != current:
            raise ValueError('different functional checkpoints or visible workload')
        boot = (directory / 'launcher/boot.log').read_text(encoding='utf8').splitlines()
        if plan.get('environment', {}).get('SAP_BENCHMARK_CAMERA') and 'fixed_camera_applied' not in boot:
            raise ValueError('fixed camera was requested but not applied')
        if ('instrumentation_only' in boot) != (variant == 'A'):
            raise ValueError('expected instrumentation-only A and SAP B')
        if run.get('visual_diagnostic_requested'):
            visual_groups.add((backend, variant))
            image = directory / 'visual/checkpoint.bmp'
            visual = run.get('visual') or {}
            if (visual.get('failures') != [] or visual.get('sha256') != sha256_file(image)
                    or (visual.get('snapshot') or {}).get('game_frame') != plan['visual_frame']):
                raise ValueError('missing or inconsistent visual checkpoint')
            if images.setdefault(backend, visual['sha256']) != visual['sha256']:
                raise ValueError('visual mismatch within backend')
        if backend == 'native':
            if not native_d3d9_loaded(directory):
                raise ValueError('missing native D3D9 evidence')
        else:
            inventory = directory / 'functional.sapchkp.runtime.jsonl'
            snapshots = inventory_snapshots(inventory)
            if not snapshots or not inspect_inventory(inventory)['complete'] or not all(
                    any(m['location'] == 'game' and m['path'].casefold() == 'd3d9.dll'
                        for m in snapshot['modules']) for snapshot in snapshots):
                raise ValueError('missing recorded D3D9 evidence')
            recorded = marker
        conditions = (plan['capture'], plan['record_plan_sha256'], marker['asi_sha256'],
                      marker['entry_sha256'], marker['player_modules'], plan['visual_frame'],
                      trace['window_mode'], trace['warmup_frames'], trace['successful_show_raster_calls'],
                      trace['camera_sha256'], plan.get('environment', {}).get('SAP_BENCHMARK_CAMERA'))
        if reference is None:
            reference = conditions
        if conditions != reference or configs.setdefault(variant, marker['ini_sha256']) != marker['ini_sha256']:
            raise ValueError('different replay inputs, settings, build or submission count')
        intervals.append((datetime.fromisoformat(proof['started_utc']), datetime.fromisoformat(proof['finished_utc'])))
        groups[backend, variant].append((path, marker))
    if visual_groups and visual_groups != set(groups):
        raise ValueError('missing visual pass for a matrix configuration')
    if len({len(group) for group in groups.values()}) != 1 or not recorded:
        raise ValueError('expected equal nonzero Native and DXVK A/B counts')
    intervals.sort()
    if any(a >= b for a, b in intervals) or any(a[1] > b[0] for a, b in zip(intervals, intervals[1:])):
        raise ValueError('invalid or overlapping measurements')
    for (backend, _), group in groups.items():
        if any(not matching_game_dependencies(recorded, marker, backend) for _, marker in group):
            raise ValueError('expected identical dependencies except verified DXVK')
    results = {}
    for name, backend in [('native', 'native'), ('dxvk', 'recorded')]:
        baseline = [path for path, _ in groups[backend, 'A']]
        candidate = [path for path, _ in groups[backend, 'B']]
        comparison = compare_observations(baseline, candidate)
        results[name] = {**comparison, 'kind': 'matched_replay_pair', 'verdict': 'approximate_gameplay',
                         'runs_per_mode': len(baseline), 'visual_checked': bool(visual_groups)}
    return results

"""Check replay CLI qualification gates without invoking or impersonating a game runner."""

import tempfile
import unittest
import json
from pathlib import Path
from unittest.mock import patch

from orchestration import CHECKPOINT_HEADER, CHECKPOINT_RECORD, compare_matrix, compare_replays, inspect_run, prepare_record, prepare_replay, write_json, inspect_checkpoints, launch_replay, full_coverage, module_signatures, game_dependency_sha256, matching_game_dependencies
from sapbench import HEADER, RECORD, summarize, compare_observations
from fixture import full_source_files
from environment import sha256_file
from session import inspect_session


class AssetRootTests(unittest.TestCase):
    def test_explicit_asset_directory(self):
        from fixture import full_source_files
        with tempfile.TemporaryDirectory() as tmp, patch.dict('os.environ', {'SAP_BENCH_ASSET_DIRS': 'ExtraModels'}):
            root = Path(tmp)
            (root / 'ExtraModels').mkdir()
            (root / 'ExtraModels/a.dff').write_bytes(b'x')
            self.assertIn('ExtraModels/a.dff', full_source_files(root)[0])

    def test_reject_relative_path(self):
        from fixture import full_source_files
        with patch.dict('os.environ', {'SAP_BENCH_ASSET_DIRS': '../assets'}):
            with self.assertRaises(ValueError):
                full_source_files(Path('.'))


class RecycledAssetsTests(unittest.TestCase):
    def test_only_large_unshared_assets_transfer_and_rehash(self):
        from fixture import transfer_asset, build_full_inventory
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            old, new = root / 'old', root / 'new'
            (old / 'models').mkdir(parents=True)
            rel = 'models/world.img'
            asset = old / rel
            asset.write_bytes(b'a' * 1048576)
            donor = (old, {rel, 'models/plugin.asi', '../world.img'})
            before = build_full_inventory(old, [rel])
            self.assertFalse(transfer_asset(donor, 'models/plugin.asi', new / 'plugin.asi'))
            self.assertFalse(transfer_asset(donor, '../world.img', new / 'world.img'))
            self.assertTrue(transfer_asset(donor, rel, new / rel))
            self.assertFalse(asset.exists())
            self.assertEqual(before, build_full_inventory(new, [rel]))
            (new / rel).write_bytes(b'changed')
            self.assertNotEqual(before, build_full_inventory(new, [rel]))

    def test_reject_donor_path(self):
        from fixture import recycle_root
        with patch.dict('os.environ', {'SAP_BENCH_RECYCLE': '../game'}):
            with self.assertRaises(ValueError):
                recycle_root(Path('game'), Path('run/fixture'))


class ReplayContractTests(unittest.TestCase):
    def test_matched_render_conditions_and_slowest_percent(self):
        def write(path, width=2560, count=101, warmup=180, extra=0, version=3, view=0, nearby=930, lod=140):
            with path.open('wb') as stream:
                stream.write(HEADER.pack(b'SAPBENCH', version, RECORD.size + (128 if version == 3 else 0), count, 5, 0, 0, 1000, warmup, count + extra))
                frame = list(RECORD.unpack(bytes(RECORD.size)))
                for i in range(count):
                    frame[:9] = [30 if i == 0 else 10, width, 1440, 1, nearby, lod, 0, 1 + (extra if not i else 0), 0]
                    stream.write(RECORD.pack(*frame))
                    if version == 3:
                        stream.write(bytes([view]) * 128)

        with tempfile.TemporaryDirectory() as root:
            a, b = Path(root) / 'a', Path(root) / 'b'
            write(a)
            write(b)
            self.assertEqual(compare_observations([a], [b])['metrics']['low_1_fps']['baseline_median'], 50)
            write(b, nearby=890, lod=132)
            compare_observations([a], [b])
            for change in (dict(nearby=619), dict(lod=68)):
                write(b, **change)
                with self.assertRaisesRegex(ValueError, 'visible workload'):
                    compare_observations([a], [b])
            write(b, version=1)
            with self.assertRaisesRegex(ValueError, 'unverified'):
                compare_observations([a], [b])
            for change in (dict(width=1280), dict(count=100), dict(warmup=90), dict(extra=1), dict(view=1)):
                with self.subTest(change=change):
                    write(b, **change)
                    with self.assertRaisesRegex(ValueError, 'incompatible'):
                        compare_observations([a], [b])

    def test_replay_observation_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'test.sapbench'
            path.write_bytes(HEADER.pack(b'SAPBENCH', 1, RECORD.size, 0, 5, 7, 0, 1000, 0, 0))
            report = summarize(path)
            self.assertEqual(report['kind'], 'replay_measurement')
            self.assertEqual(report['window_mode'], 'hidden_window')
            self.assertEqual(report['completion'], 'replay_boundary')
            self.assertFalse(report['replay_validated'])

    def test_prepare_invalid_duration(self):
        with patch('orchestration.stage_session_fixture') as stage:
            with self.assertRaises(ValueError):
                prepare_record(Path('game'), Path('asi'), Path('ini'), Path('dir'), 0)
            stage.assert_not_called()

    def test_plan_is_not_launch_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            marker = {'dependency_sha256': 'matching'}
            capture = {'capture_contract_valid': True, 'approximate_capture_ready': True, 'measured_clock_records': 10}
            capture_plan = {'fixture_marker': marker, 'environment': {'SAP_BENCHMARK_SECONDS': '60'}}
            recording = root / 'recording'
            recording.mkdir()
            write_json(recording / 'record-plan.json', capture_plan)
            with patch('orchestration.stage_session_fixture', return_value=marker), patch(
                    'orchestration.inspect_record', return_value=(capture_plan, capture)), patch('orchestration.validation_frame', return_value=7):
                plan = prepare_replay(recording, root, root, root, root, 'A', 'hidden', 0)
                self.assertEqual(set(plan['environment']) & {'SAP_BENCHMARK_REPLAY_NATIVE_TAPE',
                    'SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE', 'SAP_BENCHMARK_REPLAY_STATUS'},
                    {'SAP_BENCHMARK_REPLAY_NATIVE_TAPE', 'SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE', 'SAP_BENCHMARK_REPLAY_STATUS'})
                self.assertFalse(plan['runtime_verified'])
                self.assertFalse(plan['replay_validated'])
                with patch('orchestration.stage_matches', return_value=True):
                    report = inspect_run(root, summarize)
                self.assertFalse(report['qualified'])
                self.assertEqual(report['reason'], 'missing_runtime_evidence')
                for name in ('native-replay.json', 'observation.sapbench', 'runtime-verification.json', 'functional.sapchkp'):
                    (root / name).touch()
                with patch('orchestration.stage_matches', return_value=True):
                    report = inspect_run(root, summarize)
                self.assertFalse(report['qualified'])
                self.assertEqual(report['reason'], 'minimal_fixture_excludes_selected_installation_mods')

    def test_functional_checkpoint_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'functional.sapchkp'
            path.write_bytes(CHECKPOINT_HEADER.pack(b'SAPCHKP1', 1, CHECKPOINT_RECORD.size, 1, 0) +
                             CHECKPOINT_RECORD.pack(7, 100, 4, 2, 1.0))
            self.assertEqual(inspect_checkpoints(path, 1)['count'], 1)
            with self.assertRaises(ValueError):
                inspect_checkpoints(path, 2)

    def test_approximate_capture_requires_complete_measured_timeline(self):
        native = [{'completion': 0, 'count': 2, 'frequency': 1000}, (3, 10, 10, 1), (4, 10, 11, 2)]
        status = {b'complete': False, b'native_complete': True, b'measured_gameplay': True, b'initialization_seen': False,
                  b'diagnostic_complete': True, b'diagnostic_errors': 0, b'known_events_captured': 1, b'errors': 1,
                  b'unclassified_incoming': {b'rpc': {7: 1}}}
        def stamp(sequence, ticks):
            return {b'sequence': sequence, b'ticks': ticks, b'frame': 10}
        events = [{b'kind': b'header', b'schema': 1}, {b'kind': b'attach', b'stamp': stamp(1, 0)},
                  {b'kind': b'measure_begin', b'stamp': stamp(2, 1)},
                  {b'kind': b'event', b'name': b'onSetWeather', b'stamp': stamp(5, 12)},
                  {b'kind': b'measure_end', b'stamp': stamp(6, 1001)},
                  {b'kind': b'end', b'records': 5, b'status': status}]
        with patch('session.native_records', side_effect=lambda _: iter(native)), patch('session.semantic_records', side_effect=lambda _: iter(events)), patch('session.sha256_file', return_value='digest'):
            report = inspect_session(Path('native'), Path('events'))
            self.assertTrue(report['approximate_capture_ready'])
            self.assertFalse(report['capture_contract_valid'])
            self.assertEqual(report['unclassified_incoming_count'], 1)
            status[b'diagnostic_complete'] = False
            self.assertFalse(inspect_session(Path('native'), Path('events'))['approximate_capture_ready'])

    def test_launcher_arguments_and_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            launcher = root / 'sapbench_game_probe.exe'
            output = root / 'launcher'
            with patch.dict('os.environ', {'SAP_BENCHMARK_NATIVE_TAPE': 'stale'}), patch('orchestration.subprocess.run') as child:
                child.return_value.returncode = 2
                report = launch_replay(launcher, root, output, 30, {'SAP_BENCHMARK_TRUSTED_OFFLINE': '1', 'SAP_BENCHMARK_WINDOW': 'hidden'})
                self.assertEqual(child.call_args.args[0], [str(launcher), str(root), str(output), '30', '--session-local-world-hidden'])
                self.assertNotIn('SAP_BENCHMARK_NATIVE_TAPE', child.call_args.kwargs['env'])
                self.assertEqual(report['exit_code'], 2)
                self.assertIsNone(report['boot'])

    def test_full_scope_can_qualify_when_real_evidence_arrives(self):
        self.assertTrue(full_coverage({'coverage': 'selected_static_installation', 'dependency_files': [{'path': 'game.exe'}],
                                       'exclusions': [{'path': 'logs', 'reason': 'volatile'}], 'selected_installation_equivalent': False}))
        self.assertFalse(full_coverage({'coverage': 'minimal_game_and_client_dependencies', 'selected_installation_equivalent': True}))

    def test_native_data_config_is_retained_without_relaxing_private_configs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ('data/HANDLING.CFG', 'data/stream.ini', 'data/WEAPON.DAT', 'moonloader/config/plugin.ini'):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('username=synthetic-fixture\n', encoding='utf-8')
            paths, exclusions = full_source_files(root)
            self.assertEqual(set(paths), {'data/HANDLING.CFG', 'data/stream.ini', 'data/WEAPON.DAT'})
            self.assertIn({'path': 'moonloader/config/plugin.ini', 'reason': 'account_or_unclassified_configuration'}, exclusions)

    def test_module_evidence_binds_actual_loaded_path(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            sap = root / 'sap.asi'
            renderer = root / 'd3d9.dll'
            sap.write_bytes(b'private fixture')
            renderer.write_bytes(b'backend fixture')
            marker = {'dependency_files': [{'path': 'd3d9.dll', 'sha256': sha256_file(renderer)}], 'exclusions': []}
            modules = [
                {'location': 'game', 'path': 'sap.asi', 'file_size': sap.stat().st_size, 'sap_module': True},
                {'location': 'game', 'path': 'd3d9.dll', 'file_size': renderer.stat().st_size, 'renderer_code_owner': True},
            ]
            inventory = root / 'inventory.jsonl'
            inventory.write_text('\n'.join(json.dumps({'schema_version': 1, 'kind': 'loaded_module_inventory', 'stage': stage,
                'module_count': 2, 'complete': True, 'sap_module_seen': True, 'renderer_code_owner_seen': True, 'modules': modules})
                for stage in ('gameplay_begin', 'completion')), encoding='utf-8')
            stages, omitted, _ = module_signatures(inventory, marker, root, 'sap.asi', sap)
            self.assertEqual(stages[0][1], [('game', 'd3d9.dll')])
            self.assertEqual(omitted, [])
            renderer.write_bytes(b'different bytes')
            with self.assertRaises(ValueError):
                module_signatures(inventory, marker, root, 'sap.asi', sap)

    def test_repeated_paths_rejected_and_incomplete_runs_unqualified(self):
        with self.assertRaises(ValueError):
            compare_replays([Path('same')] * 4, summarize, None)
        with patch('orchestration.inspect_run', return_value={'qualified': False}):
            report = compare_replays([Path(str(n)) for n in range(4)], summarize, None)
        self.assertFalse(report['replay_validated'])
        self.assertNotIn('metrics', report)

    def test_two_run_comparison_reports_one_observation_per_variant(self):
        root = Path('mock-suite')
        paths = [root / 'A', root / 'B']
        runs = []
        for variant in ('A', 'B'):
            plan = {'variant': variant, 'capture': {}, 'fixture_marker': {'dependency_sha256': 'same', 'player_modules': {}, 'entry_sha256': 'same'},
                    'environment': {'SAP_BENCHMARK_WARMUP': '180'}}
            runs.append({'qualified': True, 'plan': plan, 'trace': {'sap_enabled': True},
                         'verification': {'started_utc': '2026-01-01T00:00:00+00:00' if variant == 'A' else '2026-01-01T00:01:00+00:00',
                                          'finished_utc': '2026-01-01T00:01:00+00:00' if variant == 'A' else '2026-01-01T00:02:00+00:00'}})
        with patch('orchestration.inspect_run', side_effect=runs), patch('orchestration.compare_checkpoints', return_value={'available': True, 'match': True}), patch('orchestration.compare_visual_files', return_value={'available': False}):
            result = compare_replays(paths, summarize, lambda left, right: {'metrics': {'sample_sizes': [len(left), len(right)]}})
        self.assertTrue(result['comparison_qualified'])
        self.assertFalse(result['replay_validated'])
        self.assertEqual(result['sample_counts'], {'baseline': 1, 'candidate': 1})
        self.assertFalse(result['repeated_measurements'])

    def test_matrix_requires_matched_work_and_distinct_intervals(self):
        with tempfile.TemporaryDirectory() as root:
            runs = []
            for i, (backend, variant) in enumerate((('native', 'A'), ('native', 'B'),
                                                     ('recorded', 'A'), ('recorded', 'B'))):
                run = Path(root) / str(i)
                runs.append(run)
                (run / 'launcher').mkdir(parents=True)
                (run / 'launcher/boot.log').write_text('instrumentation_only' if variant == 'A' else '')
                files = [{'path': 'game', 'sha256': 'same'}]
                marker = dict(coverage='selected_static_installation', dependency_files=files, exclusions=[],
                              asi_sha256='build', ini_sha256=variant, entry_sha256='entry', player_modules={})
                if backend == 'recorded':
                    files.append(dict(path='d3d9.dll', sha256='dxvk'))
                else:
                    marker['backend_override'] = dict(mode='native', omitted_file='d3d9.dll',
                                                      recorded_identity='DXVK', recorded_wrapper_sha256='dxvk')
                write_json(run / 'replay-plan.json', dict(backend=backend, variant=variant, fixture_marker=marker,
                           capture=dict(measured_clock_records=1, clock_records=1), record_plan_sha256='clip', visual_frame=1))
                write_json(run / 'run-report.json', dict(qualified=True, failures=[]))
                write_json(run / 'launcher/boot.json', {})
                write_json(run / 'native-replay.json', {})
                frame = list(RECORD.unpack(bytes(RECORD.size)))
                frame[:9] = [10, 2560, 1440, int(variant == 'B'), 1, 0, 0, 1, 0]
                (run / 'observation.sapbench').write_bytes(
                    HEADER.pack(b'SAPBENCH', 3, RECORD.size + 128, 1, 5, 0, 0, 1000, 0, 1) + RECORD.pack(*frame) + bytes(128))
                header = CHECKPOINT_HEADER.pack(b'SAPCHKP1', 1, CHECKPOINT_RECORD.size, 1, 0)
                (run / 'functional.sapchkp').write_bytes(header + CHECKPOINT_RECORD.pack(1, 1, 1, 0, 1.0))
                write_json(run / 'runtime-verification.json', dict(backend=backend, exit_code=0,
                           started_utc=f'2026-01-01T00:0{i}:00+00:00', finished_utc=f'2026-01-01T00:0{i}:30+00:00',
                           replay_plan_sha256=sha256_file(run / 'replay-plan.json'),
                           observation_sha256=sha256_file(run / 'observation.sapbench'),
                           launcher_report_sha256=sha256_file(run / 'launcher/boot.json'),
                           native_status_sha256=sha256_file(run / 'native-replay.json')))
            snapshots = [{'modules': [{'location': 'game', 'path': 'd3d9.dll'}]}]
            with patch('orchestration.native_d3d9_loaded', return_value=True), patch(
                    'orchestration.inspect_inventory', return_value={'complete': True}), patch(
                    'orchestration.inventory_snapshots', return_value=snapshots):
                self.assertEqual(set(compare_matrix(runs, summarize, compare_observations)), {'native', 'dxvk'})
                with self.assertRaisesRegex(ValueError, 'overlapping'):
                    compare_matrix(runs * 2, summarize, compare_observations)
                (runs[1] / 'functional.sapchkp').write_bytes(header + CHECKPOINT_RECORD.pack(1, 1, 2, 0, 1.0))
                with self.assertRaisesRegex(ValueError, 'workload'):
                    compare_matrix(runs, summarize, compare_observations)

    def test_game_inventory_excludes_only_private_helpers(self):
        game = {'path': 'd3d9.dll', 'sha256': 'game'}
        recorder = {'dependency_files': [game, {'path': 'moonloader/lib/sapbench_events.lua', 'sha256': 'record'}]}
        player = {'dependency_files': [game, {'path': 'moonloader/lib/sapbench_events.lua', 'sha256': 'play'}]}
        self.assertEqual(game_dependency_sha256(recorder), game_dependency_sha256(player))
        player['dependency_files'][0] = {'path': 'd3d9.dll', 'sha256': 'changed'}
        self.assertNotEqual(game_dependency_sha256(recorder), game_dependency_sha256(player))

    def test_native_override_may_omit_only_recorded_dxvk(self):
        game = {'path': 'data/handling.cfg', 'sha256': 'asset'}
        wrapper = {'path': 'd3d9.dll', 'sha256': 'dxvk'}
        capture = {'dependency_files': [game, wrapper]}
        stage = {'dependency_files': [game], 'backend_override': {'mode': 'native', 'omitted_file': 'd3d9.dll',
                 'recorded_identity': 'DXVK', 'recorded_wrapper_sha256': 'dxvk'}}
        self.assertTrue(matching_game_dependencies(capture, stage, 'native'))
        self.assertFalse(matching_game_dependencies(capture, stage, 'recorded'))
        stage['dependency_files'] = []
        self.assertFalse(matching_game_dependencies(capture, stage, 'native'))
        stage['dependency_files'] = [game, wrapper]
        self.assertFalse(matching_game_dependencies(capture, stage, 'native'))


if __name__ == '__main__':
    unittest.main()

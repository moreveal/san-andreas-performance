"""Prepare reversible live recording deployment artifacts without modifying GTA."""

import json
import hashlib
import subprocess
from pathlib import Path

from environment import identify, sha256_file
from fixture import copy_checked, reparse, full_source_files, build_full_inventory


def prepare_live_record(game_root, asi, ini, directory, seconds=60, lua_root=None):
    if not 1 <= seconds <= 600:
        raise ValueError('recording duration must be from 1 to 600 seconds')
    source = game_root.resolve(strict=True)
    directory = directory.resolve()
    if directory == source or directory.is_relative_to(source) or source.is_relative_to(directory):
        raise ValueError('deployment manifest must be outside the live installation')
    if not identify(source)['gta_frame_contract']:
        raise ValueError('unsupported GTA executable')
    if any(reparse(path) for path in (source, *source.parents)):
        raise ValueError('redirected live installation')
    candidates = [path for path in (Path('SanAndreasPerformance.asi'), Path('scripts/SanAndreasPerformance.asi')) if (source / path).is_file()]
    if len(candidates) != 1:
        raise ValueError('exactly one installed SAP ASI must exist')
    installed_asi = candidates[0]
    installed_ini = installed_asi.with_suffix('.ini')
    lua_root = lua_root or Path(__file__).parent / 'lua'
    directory.mkdir(parents=True, exist_ok=False)
    staged = directory / 'deployment'
    backup = directory / 'backup'
    tapes = directory / 'capture'
    tapes.mkdir()
    configuration = f"[Recording]\nNativeTape={tapes / 'native.sapctrl'}\nSemanticTape={tapes / 'events.sapevent'}\nCheckpoints={tapes / 'functional.sapchkp'}\nSeconds={seconds}\n"
    sidecar = staged / 'SAPBenchRecord.ini'
    sidecar.parent.mkdir(parents=True)
    sidecar.write_text(configuration, encoding='utf-8')
    additions = {
        installed_asi: asi,
        installed_ini: ini,
        Path('moonloader/sapbench_record.lua'): lua_root / 'sapbench_record.lua',
        Path('moonloader/lib/sapbench_tape.lua'): lua_root / 'sapbench_tape.lua',
        Path('moonloader/lib/sapbench_events.lua'): lua_root / 'sapbench_events.lua',
    }
    for relative, local in additions.items():
        copy_checked(local, staged / relative)
    entries = []
    for relative in [*additions, Path('SAPBenchRecord.ini')]:
        live = source / relative
        if any(reparse(parent) for parent in (live, *live.parents)):
            raise ValueError('redirected live deployment target')
        before = None
        if live.exists():
            saved = backup / relative
            copy_checked(live, saved)
            before = sha256_file(saved)
            if sha256_file(live) != before:
                raise ValueError('live file changed while preparing backup')
        entries.append({'relative_path': relative.as_posix(), 'installed_before_sha256': before,
                        'backup': str(backup / relative) if before else None,
                        'deployment_file': str(staged / relative), 'deployment_sha256': sha256_file(staged / relative),
                        'restore_action': 'replace_with_verified_backup' if before else 'remove_only_if_deployment_hash_matches'})
    report = {'kind': 'live_record_deployment_plan', 'schema_version': 1, 'source': str(source),
              'capture_directory': str(tapes), 'entries': entries, 'installed_asi': installed_asi.as_posix(),
              'live_changes_applied': False, 'one_shot_restore': True,
              'restore_precondition': 'all current targets must match the recorded deployment hashes before any restoration'}
    with (directory / 'deployment-plan.json').open('x', encoding='utf-8') as stream:
        json.dump(report, stream, indent=2)
    paths, exclusions = full_source_files(source)
    _, entries = build_full_inventory(source, paths)
    for name in ('sapbench_tape.lua', 'sapbench_events.lua'):
        relative = f'moonloader/lib/{name}'
        entries.append({'path': relative, 'sha256': sha256_file(staged / relative)})
    entries.sort(key=lambda item: item['path'].casefold())
    dependencies = hashlib.sha256(json.dumps(entries, sort_keys=True).encode('utf-8')).hexdigest()
    marker = {'kind': 'live_record_fixture', 'schema_version': 1, 'source': str(source),
              'coverage': 'selected_static_installation', 'selected_installation_equivalent': False,
              'dependency_sha256': dependencies, 'dependency_files': entries, 'exclusions': exclusions,
              'source_static_files': paths, 'runtime_verified': False, 'replay_validated': False}
    capture = {'kind': 'live_record_plan', 'schema_version': 1, 'fixture': str(source), 'fixture_marker': marker,
               'deployment_plan': str(directory / 'deployment-plan.json'), 'deployment_root': str(staged),
               'environment': {'SAP_BENCHMARK_SECONDS': str(seconds)}, 'runtime_verified': False, 'replay_validated': False}
    with (tapes / 'record-plan.json').open('x', encoding='utf-8') as stream:
        json.dump(capture, stream, indent=2)
    return report


def require_game_stopped():
    import csv
    import subprocess
    completed = subprocess.run(['tasklist.exe', '/FI', 'IMAGENAME eq gta_sa.exe', '/FO', 'CSV', '/NH'],
                               check=True, capture_output=True, text=True, errors='replace', timeout=15,
                               creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    if any(row and row[0].casefold() == 'gta_sa.exe' for row in csv.reader(completed.stdout.splitlines())):
        raise ValueError('close all gta_sa.exe processes before changing recording files')
    # tasklist can report API errors through an exit status or stderr.
    if completed.stderr.strip():
        raise ValueError('could not verify whether GTA is running')


def existing_hash(path):
    if reparse(path):
        raise ValueError(f'redirected transaction target: {path}')
    if not path.exists():
        return None
    if not path.is_file():
        raise ValueError(f'not a regular transaction file: {path}')
    return sha256_file(path)


def checked_path(root, relative):
    path = root / relative
    if not path.is_relative_to(root) or any(reparse(parent) for parent in (path, *path.parents)):
        raise ValueError(f'redirected or out-of-scope transaction file: {relative}')
    return path


def load_transaction(manifest):
    if any(reparse(path) for path in (manifest.absolute(), *manifest.absolute().parents)):
        raise ValueError('redirected deployment manifest')
    manifest = manifest.resolve(strict=True)
    directory = manifest.parent
    plan = json.loads(manifest.read_text(encoding='utf-8'))
    if plan.get('kind') != 'live_record_deployment_plan' or plan.get('schema_version') != 1:
        raise ValueError('invalid recording deployment manifest')
    root = Path(plan['source'])
    if not root.is_absolute() or root.resolve(strict=True) != root or root.is_relative_to(directory) or directory.is_relative_to(root):
        raise ValueError('invalid live installation or deployment directory')
    if any(reparse(parent) for parent in (root, *root.parents)) or not identify(root)['gta_frame_contract']:
        raise ValueError('invalid selected GTA installation')
    asi = plan['installed_asi']
    if asi not in ('SanAndreasPerformance.asi', 'scripts/SanAndreasPerformance.asi'):
        raise ValueError('unsupported SAP installation target')
    expected_paths = {asi, str(Path(asi).with_suffix('.ini')).replace('\\', '/'), 'SAPBenchRecord.ini',
                      'moonloader/sapbench_record.lua', 'moonloader/lib/sapbench_tape.lua', 'moonloader/lib/sapbench_events.lua'}
    entries = plan['entries']
    if len(entries) != len(expected_paths) or {e['relative_path'] for e in entries} != expected_paths:
        raise ValueError('deployment manifest contains unexpected or duplicate targets')
    if not (directory / 'capture' / 'record-plan.json').is_file():
        raise ValueError('recording preparation did not finish')
    records = []
    for entry in entries:
        relative = entry['relative_path']
        target = checked_path(root, relative)
        before = entry['installed_before_sha256']
        after = entry['deployment_sha256']
        deployment = checked_path(directory / 'deployment', relative)
        backup = checked_path(directory / 'backup', relative) if before else None
        if not target.parent.is_dir() or Path(entry['deployment_file']) != deployment or (Path(entry['backup']) if before else entry['backup']) != backup:
            raise ValueError(f'invalid deployment file locations: {relative}')
        if existing_hash(deployment) != after or not after or (backup and existing_hash(backup) != before):
            raise ValueError(f'deployment or backup changed: {relative}')
        records.append({'relative': relative, 'target': target, 'before': before, 'after': after,
                        'deployment': deployment, 'backup': backup})
    return manifest, records


def move_exclusive(source, destination):
    import os
    if os.name != 'nt':
        raise ValueError('live recording transactions require Windows exclusive rename semantics')
    # Windows os.rename raises FileExistsError instead of replacing its destination.
    os.rename(source, destination)


def temporary_sibling(path, label):
    import uuid
    return path.parent / ('.sapbench-' + label + '-' + uuid.uuid4().hex + '.tmp')


def remove_verified(path, expected):
    if existing_hash(path) == expected and expected is not None:
        path.unlink()


def install_operation(record, expected, replacement, replacement_hash, journal):
    import os
    import shutil
    target = record['target']
    require_game_stopped()
    if existing_hash(target) != expected:
        raise ValueError(f'live target changed concurrently: {record["relative"]}')
    temp = None
    hold = None
    step = {'record': record, 'old_hash': expected, 'new_hash': replacement_hash, 'hold': None, 'installed': False}
    journal.append(step)
    try:
        if replacement is not None:
            temp = temporary_sibling(target, 'new')
            with replacement.open('rb') as source, temp.open('xb') as destination:
                shutil.copyfileobj(source, destination)
                destination.flush()
                os.fsync(destination.fileno())
            if existing_hash(temp) != replacement_hash:
                raise ValueError(f'prepared replacement changed: {record["relative"]}')
        require_game_stopped()
        if expected is not None:
            hold = temporary_sibling(target, 'hold')
            move_exclusive(target, hold)
            step['hold'] = hold
            # A change in the interval before rename is preserved, never overwritten.
            if existing_hash(hold) != expected:
                raise ValueError(f'live target changed while being reserved: {record["relative"]}')
        if temp is not None:
            move_exclusive(temp, target)
            step['installed'] = True
            temp = None
        elif target.exists():
            raise ValueError(f'live target appeared during removal: {record["relative"]}')
    finally:
        if temp is not None:
            remove_verified(temp, replacement_hash)


def rollback(journal):
    errors = []
    for step in reversed(journal):
        target = step['record']['target']
        hold = step['hold']
        quarantine = None
        try:
            # Never displace a file that someone else changed during the operation.
            if step['installed']:
                require_game_stopped()
                if existing_hash(target) != step['new_hash']:
                    raise ValueError('new target changed concurrently; preserved')
                quarantine = temporary_sibling(target, 'rollback')
                move_exclusive(target, quarantine)
                if existing_hash(quarantine) != step['new_hash']:
                    move_exclusive(quarantine, target)
                    raise ValueError('new target changed during rollback; preserved')
                if hold is not None:
                    move_exclusive(hold, target)
                remove_verified(quarantine, step['new_hash'])
            elif hold is not None:
                require_game_stopped()
                # Hold contains the exact bytes that were moved, potentially a
                # concurrent modification. Restore it only to an absent target.
                move_exclusive(hold, target)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            errors.append({'relative_path': step['record']['relative'], 'error': str(error),
                           'retained_original': str(hold) if hold and hold.exists() else None,
                           'retained_replacement': str(quarantine) if quarantine and quarantine.exists() else None})
    return errors


def transact_live_record(manifest, restore=False):
    manifest, records = load_transaction(manifest)
    directory = manifest.parent
    operation = 'restore' if restore else 'apply'
    result_path = directory / f'{operation}-status.json'
    lock = directory / 'live-record.lock'
    with lock.open('x', encoding='utf-8') as stream:
        stream.write(operation)
    journal = []
    result = {'kind': f'live_record_{operation}', 'schema_version': 1, 'manifest_sha256': sha256_file(manifest),
              'passed': False, 'files': []}
    try:
        if result_path.exists():
            raise ValueError(f'{operation} was already attempted; inspect the existing status')
        prior = directory / 'apply-status.json'
        if restore:
            applied = json.loads(prior.read_text(encoding='utf-8')) if prior.is_file() else {}
            if applied.get('passed') is not True or applied.get('manifest_sha256') != result['manifest_sha256']:
                raise ValueError('no successful application exists for this exact deployment')
        require_game_stopped()
        for record in records:
            expected = record['after'] if restore else record['before']
            if existing_hash(record['target']) != expected:
                raise ValueError(f'live target does not match expected hash: {record["relative"]}')
        # Apply the sidecar last, restore removes it first.
        records.sort(key=lambda e: e['relative'] == 'SAPBenchRecord.ini', reverse=restore)
        for record in records:
            expected = record['after'] if restore else record['before']
            replacement = record['backup'] if restore else record['deployment']
            replacement_hash = record['before'] if restore else record['after']
            install_operation(record, expected, replacement, replacement_hash, journal)
        for step in journal:
            if existing_hash(step['record']['target']) != step['new_hash']:
                raise ValueError(f'live target changed after replacement: {step["record"]["relative"]}')
        result['passed'] = True
        result['files'] = [{'relative_path': step['record']['relative'], 'sha256': step['new_hash']} for step in journal]
        retained = []
        for step in journal:
            if step['hold'] is not None:
                try:
                    remove_verified(step['hold'], step['old_hash'])
                except OSError:
                    pass
                if step['hold'].exists():
                    retained.append(str(step['hold']))
        if retained:
            result['retained_originals'] = retained
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        result['error'] = str(error)
        result['rollback_errors'] = rollback(journal)
    finally:
        try:
            if not result_path.exists():
                # A preflight rejection or clean rollback is retryable. Keep
                # each failed attempt for diagnosis without reserving success.
                if not result['passed'] and not result.get('rollback_errors'):
                    import uuid
                    status_path = directory / f'{operation}-failed-{uuid.uuid4().hex}.json'
                else:
                    status_path = result_path
                result['status_file'] = str(status_path)
                with status_path.open('x', encoding='utf-8') as stream:
                    json.dump(result, stream, indent=2)
        finally:
            lock.unlink()
    return result

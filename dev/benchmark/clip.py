"""Derive a shorter benchmark input prefix from a complete measured recording."""

import math
import struct
from pathlib import Path

from environment import sha256_file
from orchestration import CHECKPOINT_HEADER, CHECKPOINT_RECORD, inspect_record, inspect_checkpoints, write_json
from session import MAX_RECORD, NATIVE_HEADER, NATIVE_RECORD, decode_value, inspect_session, native_records


U32 = struct.Struct('<I')


def encode_metadata(value):
    """Encode generated journal metadata; never rewrite recorded gameplay payloads."""
    if type(value) is bool:
        return b'y' if value else b'f'
    if type(value) in (int, float):
        if not math.isfinite(value) or abs(value) > 2**53:
            raise ValueError('invalid generated metadata number')
        return b'd' + struct.pack('<d', value)
    if isinstance(value, bytes):
        return b's' + U32.pack(len(value)) + value
    if isinstance(value, dict):
        keys = sorted(value, key=lambda key: (isinstance(key, bytes), key))
        return b't' + U32.pack(len(keys)) + b''.join(encode_metadata(key) + encode_metadata(value[key]) for key in keys)
    raise ValueError('unsupported benchmark metadata')


def raw_events(path):
    with path.open('rb') as stream:
        if stream.read(8) != b'SAPEVNT1':
            raise ValueError('unsupported semantic tape')
        while prefix := stream.read(U32.size):
            size, = U32.unpack(prefix)
            if not 0 < size <= MAX_RECORD:
                raise ValueError('invalid semantic record length')
            payload = stream.read(size)
            if len(payload) != size:
                raise ValueError('truncated semantic record')
            yield prefix + payload, decode_value(payload)


def write_metadata(stream, record):
    payload = encode_metadata(record)
    if len(payload) > MAX_RECORD:
        raise ValueError('generated metadata exceeds tape record capacity')
    stream.write(U32.pack(len(payload)))
    stream.write(payload)


def cutoff_clock(native_path, begin, end, frames):
    records = native_records(native_path)
    header = next(records)
    kept = clocks = controls = measured = 0
    for seq, frame, ticks, kind in records:
        if kind == 1 and begin < seq < end:
            if measured == frames:
                return header, {'sequence': seq, 'frame': frame, 'ticks': ticks}, kept, clocks, controls
            measured += 1
        kept += 1
        clocks += kind == 1
        controls += kind == 2
    raise ValueError('no subsequent recorded clock available for clip cutoff')


def copy_bytes(source, destination, count):
    while count:
        chunk = source.read(min(count, 1024 * 1024))
        if not chunk:
            raise ValueError('source input ended before requested prefix')
        destination.write(chunk)
        count -= len(chunk)


def incoming_metadata(report, name):
    return {kind.encode('ascii'): {int(event_id): count for event_id, count in report[name].get(kind, {}).items()}
            for kind in ('rpc', 'packet')}


def clip_record(recording, frames, directory):
    recording = recording.resolve(strict=True)
    directory = directory.resolve()
    plan, capture = inspect_record(recording, verify_live=False)
    if plan.get('derived_clip'):
        raise ValueError('derive clips from the original measured session')
    if not 1 <= frames < capture['measured_clock_records']:
        raise ValueError('clip frame count must be positive and smaller than source measured frame count')
    game = Path(plan['fixture']).resolve(strict=True)
    if any(directory == root or directory.is_relative_to(root) or root.is_relative_to(directory) for root in (recording, game)):
        raise ValueError('clip directory must be separate from the source recording and game')
    checkpoint = inspect_checkpoints(recording / 'functional.sapchkp', capture['clock_records'])
    header, cutoff, native_count, clock_count, control_count = cutoff_clock(
        recording / 'native.sapctrl', capture['measurement_begin_sequence'], capture['measurement_end_sequence'], frames)
    directory.mkdir(parents=True, exist_ok=False)
    known_events = 0
    initialization = False
    with (recording / 'native.sapctrl').open('rb') as source, (directory / 'native.sapctrl').open('xb') as destination:
        source.seek(NATIVE_HEADER.size)
        destination.write(NATIVE_HEADER.pack(b'SAPCTRL1', 1, NATIVE_RECORD.size, native_count, 0,
                                             header['frequency'], clock_count, control_count))
        copy_bytes(source, destination, native_count * NATIVE_RECORD.size)
    with (recording / 'functional.sapchkp').open('rb') as source, (directory / 'functional.sapchkp').open('xb') as destination:
        source.seek(CHECKPOINT_HEADER.size)
        destination.write(CHECKPOINT_HEADER.pack(b'SAPCHKP1', 1, CHECKPOINT_RECORD.size, clock_count, 0))
        copy_bytes(source, destination, clock_count * CHECKPOINT_RECORD.size)
    # The source header's duration describes the full capture. Re-encode just
    # that benchmark metadata, then copy every retained stamped record verbatim.
    raw_records = raw_events(recording / 'events.sapevent')
    _, source_header = next(raw_records)
    begin_ticks = next((event[b'stamp'][b'ticks'] for _, event in raw_records if event[b'kind'] == b'measure_begin'), None)
    raw_records.close()
    if begin_ticks is None:
        raise ValueError('source lacks measurement start')
    seconds = (cutoff['ticks'] - begin_ticks) / header['frequency']
    if seconds <= 0:
        raise ValueError('invalid measured clip duration')
    duration = min(600, max(1, math.ceil(seconds)))
    metadata = {**source_header[b'metadata'], b'duration_seconds': duration,
                b'derived_benchmark_clip': True, b'source_duration_seconds': source_header[b'metadata'][b'duration_seconds']}
    with (directory / 'events.sapevent').open('xb') as destination:
        destination.write(b'SAPEVNT1')
        write_metadata(destination, {**source_header, b'metadata': metadata})
        raw_records = raw_events(recording / 'events.sapevent')
        next(raw_records)
        retained = 0
        for raw, event in raw_records:
            stamp = event.get(b'stamp')
            if stamp is None or stamp[b'sequence'] >= cutoff['sequence']:
                break
            if event[b'kind'] == b'event':
                known_events += 1
                initialization |= event.get(b'name') == b'onInitGame'
            destination.write(raw)
            retained += 1
        raw_records.close()
        if not known_events:
            raise ValueError('clip prefix lacks measured gameplay events')
        write_metadata(destination, {b'kind': b'measure_end', b'derived_benchmark_cutoff': True,
                                     b'stamp': {key.encode('ascii'): value for key, value in cutoff.items()}})
        footer = {
            b'complete': False, b'diagnostic_complete': True, b'derived_benchmark_clip': True,
            b'initialization_seen': initialization, b'measured_gameplay': True, b'native_complete': True,
            b'known_events_captured': known_events, b'diagnostic_errors': 0, b'errors': capture.get('adapter_errors') or 0,
            b'unclassified_incoming': incoming_metadata(capture, 'unclassified_incoming'),
            b'excluded_incoming': incoming_metadata(capture, 'excluded_incoming'),
            b'incoming_counts_scope': b'full_source_capture_upper_bound', b'replay_validated': False,
        }
        write_metadata(destination, {b'kind': b'end', b'records': retained + 2, b'status': footer})
    result = inspect_session(directory / 'native.sapctrl', directory / 'events.sapevent')
    if not result['approximate_capture_ready'] or result['measured_clock_records'] != frames:
        raise ValueError('derived clip did not pass the measured input contract')
    prefix_checkpoint = inspect_checkpoints(directory / 'functional.sapchkp', clock_count)
    provenance = {
        'source_recording': str(recording), 'source_record_plan_sha256': sha256_file(recording / 'record-plan.json'),
        'source_native_sha256': capture['native_tape_sha256'], 'source_semantic_sha256': capture['event_tape_sha256'],
        'source_checkpoint_sha256': checkpoint['sha256'], 'source_measured_frames': capture['measured_clock_records'],
        'source_runtime_inventory': capture.get('runtime_inventory'),
        'clip_native_sha256': result['native_tape_sha256'], 'clip_semantic_sha256': result['event_tape_sha256'],
        'clip_checkpoint_sha256': prefix_checkpoint['sha256'], 'cutoff': cutoff, 'measured_frames': frames,
        'measured_seconds': result['measured_seconds'], 'retained_known_events': known_events,
        'incoming_counts_scope': 'full_source_capture_upper_bound', 'synthesized_gameplay_events': 0,
    }
    environment = {**plan['environment'], 'SAP_BENCHMARK_SECONDS': str(duration)}
    for key, name in (('SAP_BENCHMARK_NATIVE_TAPE', 'native.sapctrl'), ('SAP_BENCHMARK_SEMANTIC_TAPE', 'events.sapevent'),
                      ('SAP_BENCHMARK_CHECKPOINTS', 'functional.sapchkp')):
        if key in environment:
            environment[key] = str(directory / name)
    clip_plan = {**plan, 'derived_clip': provenance, 'runtime_verified': False, 'replay_validated': False,
                 'environment': environment}
    write_json(directory / 'record-plan.json', clip_plan)
    return {'kind': 'derived_benchmark_clip', 'schema_version': 1, 'directory': str(directory),
            'provenance': provenance, 'capture': result, 'replay_validated': False}

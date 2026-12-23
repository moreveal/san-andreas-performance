"""Tiny synthetic tape fixture only; never clip or launch the real benchmark here."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from clip import clip_record, write_metadata, raw_events
from environment import sha256_file
from orchestration import CHECKPOINT_HEADER, CHECKPOINT_RECORD, write_json
from session import NATIVE_HEADER, NATIVE_RECORD, NATIVE_CLOCK, inspect_session


class ClipTests(unittest.TestCase):
    def test_prefix_preserves_native_and_gameplay_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source = root / 'source'
            source.mkdir()
            game = root / 'game'
            game.mkdir()
            destination = root / 'clip'
            clock = lambda frame: NATIVE_CLOCK.pack(frame, 60, 1, 1, 1, 1, 1, *([0] * 12)).ljust(136, b'\0')
            native = [(1, 0, 0, 1), (2, 0, 1, 2), (6, 1, 5, 1), (7, 1, 6, 2),
                      (9, 2, 100, 1), (10, 2, 101, 2), (11, 3, 200, 1), (12, 3, 201, 2)]
            encoded = [NATIVE_RECORD.pack(seq, frame, ticks, kind, clock(frame) if kind == 1 else bytes(136))
                       for seq, frame, ticks, kind in native]
            (source / 'native.sapctrl').write_bytes(NATIVE_HEADER.pack(b'SAPCTRL1', 1, NATIVE_RECORD.size, 8, 0, 1000, 4, 4) + b''.join(encoded))
            checkpoints = [CHECKPOINT_RECORD.pack(frame, frame * 10, 4, 2, 1.0) for frame in range(4)]
            (source / 'functional.sapchkp').write_bytes(CHECKPOINT_HEADER.pack(b'SAPCHKP1', 1, CHECKPOINT_RECORD.size, 4, 0) + b''.join(checkpoints))
            def stamp(sequence, frame, ticks):
                return {b'sequence': sequence, b'frame': frame, b'ticks': ticks}
            records = [
                {b'kind': b'header', b'schema': 1, b'metadata': {b'duration_seconds': 1}},
                {b'kind': b'attach', b'stamp': stamp(3, 0, 2)},
                {b'kind': b'event', b'name': b'onInitGame', b'stamp': stamp(4, 0, 3), b'args': {1: b'fixture'}},
                {b'kind': b'measure_begin', b'stamp': stamp(5, 0, 4)},
                {b'kind': b'event', b'name': b'onSetWeather', b'stamp': stamp(8, 1, 7), b'args': {1: 5}},
                {b'kind': b'measure_end', b'stamp': stamp(13, 3, 300)},
                {b'kind': b'end', b'records': 6, b'status': {b'complete': True, b'initialization_seen': True, b'native_complete': True,
                    b'measured_gameplay': True, b'errors': 0, b'diagnostic_errors': 0, b'diagnostic_complete': True,
                    b'known_events_captured': 2, b'unclassified_incoming': {b'rpc': {}, b'packet': {}}, b'excluded_incoming': {b'rpc': {}, b'packet': {}}}},
            ]
            with (source / 'events.sapevent').open('wb') as stream:
                stream.write(b'SAPEVNT1')
                for record in records:
                    write_metadata(stream, record)
            plan = {'kind': 'record_plan', 'fixture': str(game), 'fixture_marker': {}, 'environment': {'SAP_BENCHMARK_SECONDS': '1'}}
            write_json(source / 'record-plan.json', plan)
            capture = inspect_session(source / 'native.sapctrl', source / 'events.sapevent')
            self.assertTrue(capture['approximate_capture_ready'])
            with patch('clip.inspect_record', return_value=(plan, capture)):
                report = clip_record(source, 1, destination)
            clipped = report['capture']
            self.assertTrue(clipped['approximate_capture_ready'])
            self.assertFalse(clipped['capture_contract_valid'])
            self.assertEqual(clipped['capture_fidelity'], 'approximate_measured_prefix')
            self.assertEqual(clipped['measured_clock_records'], 1)
            self.assertEqual(clipped['measurement_end_sequence'], 9)
            self.assertEqual((destination / 'native.sapctrl').read_bytes()[NATIVE_HEADER.size:], b''.join(encoded[:4]))
            self.assertEqual((destination / 'functional.sapchkp').read_bytes()[CHECKPOINT_HEADER.size:], b''.join(checkpoints[:2]))
            original_records = list(raw_events(source / 'events.sapevent'))
            clipped_records = list(raw_events(destination / 'events.sapevent'))
            self.assertEqual([raw for raw, _ in original_records[1:5]], [raw for raw, _ in clipped_records[1:5]])
            self.assertEqual(report['provenance']['source_semantic_sha256'], sha256_file(source / 'events.sapevent'))
            self.assertEqual(report['provenance']['synthesized_gameplay_events'], 0)


if __name__ == '__main__':
    unittest.main()

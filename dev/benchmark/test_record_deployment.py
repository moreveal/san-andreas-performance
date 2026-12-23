"""Exercise deployment transactions only in temporary test fixtures."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from record_deployment import prepare_live_record, transact_live_record, install_operation


class DeploymentTests(unittest.TestCase):
    def setup_fixture(self, root):
        game = root / 'game'
        (game / 'scripts').mkdir(parents=True)
        (game / 'moonloader/lib').mkdir(parents=True)
        (game / 'scripts/SanAndreasPerformance.asi').write_bytes(b'old')
        (game / 'moonloader/lib/sapbench_tape.lua').write_bytes(b'prior script')
        asi = root / 'new.asi'
        asi.write_bytes(b'private')
        ini = root / 'new.ini'
        ini.write_bytes(b'[Test]\n')
        directory = root / 'deployment'
        prepare_live_record(game, asi, ini, directory)
        return game, directory / 'deployment-plan.json'

    @patch('record_deployment.identify', return_value={'gta_frame_contract': True})
    @patch('record_deployment.require_game_stopped')
    def test_apply_and_restore(self, *_):
        with tempfile.TemporaryDirectory() as tmp:
            game, manifest = self.setup_fixture(Path(tmp).resolve())
            self.assertTrue(transact_live_record(manifest)['passed'])
            self.assertEqual((game / 'scripts/SanAndreasPerformance.asi').read_bytes(), b'private')
            self.assertTrue((game / 'SAPBenchRecord.ini').is_file())
            self.assertTrue(transact_live_record(manifest, restore=True)['passed'])
            self.assertEqual((game / 'scripts/SanAndreasPerformance.asi').read_bytes(), b'old')
            self.assertEqual((game / 'moonloader/lib/sapbench_tape.lua').read_bytes(), b'prior script')
            self.assertFalse((game / 'SAPBenchRecord.ini').exists())
            self.assertFalse((game / 'scripts/SanAndreasPerformance.ini').exists())

    @patch('record_deployment.identify', return_value={'gta_frame_contract': True})
    @patch('record_deployment.require_game_stopped')
    def test_concurrent_original_change_rejected(self, *_):
        with tempfile.TemporaryDirectory() as tmp:
            game, manifest = self.setup_fixture(Path(tmp).resolve())
            target = game / 'scripts/SanAndreasPerformance.asi'
            target.write_bytes(b'changed outside deployment')
            self.assertFalse(transact_live_record(manifest)['passed'])
            self.assertEqual(target.read_bytes(), b'changed outside deployment')
            self.assertFalse((game / 'SAPBenchRecord.ini').exists())

    @patch('record_deployment.identify', return_value={'gta_frame_contract': True})
    @patch('record_deployment.require_game_stopped')
    def test_partial_apply_rolls_back(self, *_):
        with tempfile.TemporaryDirectory() as tmp:
            game, manifest = self.setup_fixture(Path(tmp).resolve())
            calls = 0

            def fail_second(*args):
                nonlocal calls
                calls += 1
                if calls == 2:
                    raise OSError('injected file failure')
                install_operation(*args)

            with patch('record_deployment.install_operation', side_effect=fail_second):
                report = transact_live_record(manifest)
            self.assertFalse(report['passed'])
            self.assertEqual(report['rollback_errors'], [])
            self.assertEqual((game / 'scripts/SanAndreasPerformance.asi').read_bytes(), b'old')
            self.assertFalse((game / 'SAPBenchRecord.ini').exists())


if __name__ == '__main__':
    unittest.main()

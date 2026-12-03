import tempfile
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'windoesnot'))
from controller_inventory import list_controllers


class InventoryTest(unittest.TestCase):
    def test_discovery_and_hot_unplug(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'js0' / 'device').mkdir(parents=True)
            (root / 'js0' / 'device' / 'name').write_text('Xbox pad\n')
            (root / 'js1' / 'device').mkdir(parents=True)
            (root / 'event0').mkdir()
            (root / 'js-not-a-device').mkdir()
            self.assertEqual(list_controllers(root), [{'name': 'Xbox pad', 'node': '/dev/input/js0', 'transport': 'other'}])
            (root / 'js0' / 'device' / 'name').unlink()
            self.assertEqual(list_controllers(root), [])

    def test_missing_input_directory(self):
        self.assertEqual(list_controllers(Path('/nonexistent-wdn-input')), [])

    def test_usb_and_bluetooth(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for index, bus in enumerate(('0003', '0005')):
                device = root / ('js%d' % index) / 'device'
                (device / 'id').mkdir(parents=True)
                (device / 'name').write_text('Controller %d' % index)
                (device / 'id' / 'bustype').write_text(bus)
            self.assertEqual([item['transport'] for item in list_controllers(root)], ['usb', 'bluetooth'])


if __name__ == '__main__':
    unittest.main()

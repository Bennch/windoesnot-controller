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
            self.assertEqual(list_controllers(root), [{'name': 'Xbox pad', 'node': '/dev/input/js0', 'transport': 'other',
                                                           'rumble': False, 'battery': None}])
            (root / 'js0' / 'device' / 'name').unlink()
            self.assertEqual(list_controllers(root), [])

    def test_emulated_pads_are_not_listed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for js, name in (('js0', 'ZhiXu Gamepad'), ('js1', 'DSTX Virtual Xpad #1')):
                (root / js / 'device').mkdir(parents=True)
                (root / js / 'device' / 'name').write_text(name + '\n')
            self.assertEqual([c['name'] for c in list_controllers(root)], ['ZhiXu Gamepad'])

    def test_missing_input_directory(self):
        self.assertEqual(list_controllers(Path('/nonexistent-wdn-input')), [])

    def test_usb_strings_replace_misleading_kernel_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            usb = root / 'usb1'
            (usb / 'input0' / 'id').mkdir(parents=True)
            (usb / 'product').write_text('Controller\n')
            (usb / 'manufacturer').write_text('ZhiXu\n')
            (usb / 'input0' / 'name').write_text('Microsoft X-Box 360 pad')
            (usb / 'input0' / 'id' / 'bustype').write_text('0003')
            (root / 'input').mkdir()
            (root / 'input' / 'js0').mkdir()
            (root / 'input' / 'js0' / 'device').symlink_to(usb / 'input0')
            self.assertEqual(list_controllers(root / 'input')[0]['name'], 'ZhiXu Controller')

    def test_battery(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / 'js0' / 'device'
            (device / 'power_supply' / 'pad').mkdir(parents=True)
            (device / 'name').write_text('Pad')
            (device / 'power_supply' / 'pad' / 'capacity').write_text('73\n')
            self.assertEqual(list_controllers(Path(tmp))[0]['battery'], 73)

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

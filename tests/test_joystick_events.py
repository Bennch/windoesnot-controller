import struct
import sys
import unittest
from unittest import mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'windoesnot'))
from joystick_events import apply_events, read_control_maps, JSIOCGAXES, JSIOCGAXMAP, JSIOCGBTNMAP


class EventsTest(unittest.TestCase):
    def test_kernel_control_mapping(self):
        def fake_ioctl(_fd, request, data, _mutate):
            if request == JSIOCGAXES:
                data[0] = 4
            elif request == JSIOCGAXMAP:
                data[:4] = bytes([0, 1, 3, 4])
            elif request == JSIOCGBTNMAP:
                data[:8] = struct.pack('=4H', 0x130, 0x131, 0x134, 0x133)
        with mock.patch('joystick_events.fcntl.ioctl', side_effect=fake_ioctl):
            axes, buttons = read_control_maps(10)
        self.assertEqual((axes[0], axes[3], axes[4]), (0, 2, 3))
        self.assertEqual((buttons[0x130], buttons[0x134]), (0, 2))

    def test_kernel_mapping_unavailable(self):
        with mock.patch('joystick_events.fcntl.ioctl', side_effect=OSError('unsupported')):
            self.assertEqual(read_control_maps(10), ({}, {}))

    def test_press_release_axis_and_initial_values(self):
        buttons, axes = {}, {}
        data = b''.join((struct.pack('=IhBB', 0, 1, 0x81, 3),
                         struct.pack('=IhBB', 1, -16000, 0x82, 2),
                         struct.pack('=IhBB', 2, 0, 1, 3)))
        self.assertEqual(apply_events(data, buttons, axes), b'')
        self.assertEqual(buttons, {3: False})
        self.assertEqual(axes, {2: -16000})

    def test_fragmented_input(self):
        buttons, axes = {}, {}
        event = struct.pack('=IhBB', 0, 1, 1, 7)
        remainder = apply_events(event[:5], buttons, axes)
        self.assertEqual(buttons, {})
        self.assertEqual(apply_events(remainder + event[5:], buttons, axes), b'')
        self.assertEqual(buttons, {7: True})


if __name__ == '__main__':
    unittest.main()

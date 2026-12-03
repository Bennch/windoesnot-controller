import contextlib
import io
import json
from pathlib import Path
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'windoesnot'))
import controller_stream


class StreamTest(unittest.TestCase):
    def test_selects_requested_connected_device(self):
        devices = [{'name': 'USB pad', 'node': '/dev/input/js0', 'transport': 'usb'},
                   {'name': 'BT pad', 'node': '/dev/input/js1', 'transport': 'bluetooth'}]
        stdin = mock.Mock()
        stdin.fileno.return_value = 50

        def read(fd, _size):
            if fd == 50:
                return b'/dev/input/js1\n'
            raise BlockingIOError()

        output = io.StringIO()
        with mock.patch.object(controller_stream.sys, 'stdin', stdin), \
             mock.patch.object(controller_stream, 'list_controllers', return_value=devices), \
             mock.patch.object(controller_stream.fcntl, 'fcntl', return_value=0), \
             mock.patch.object(controller_stream.os, 'read', side_effect=read), \
             mock.patch.object(controller_stream.os, 'open', return_value=51), \
             mock.patch.object(controller_stream, 'read_control_maps', return_value=({}, {})), \
             mock.patch.object(controller_stream.time, 'sleep', side_effect=StopIteration), \
             contextlib.redirect_stdout(output):
            with self.assertRaises(StopIteration):
                controller_stream.main()
        result = json.loads(output.getvalue())
        self.assertEqual(result['selected'], '/dev/input/js1')
        self.assertTrue(result['accessible'])
        self.assertEqual(len(result['devices']), 2)


if __name__ == '__main__':
    unittest.main()

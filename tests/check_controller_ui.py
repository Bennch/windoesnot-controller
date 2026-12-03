#!/usr/bin/env python3
"""Exercise the live GTK view with synthetic joystick events on a display."""
import errno
import os
from pathlib import Path
import struct
import sys
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'windoesnot'))
import controller_test
from gi.repository import GLib

event = struct.pack('=IhBB', 0, 1, 0x81, 0) + struct.pack('=IhBB', 0, 16384, 0x82, 1)
reads = [event]
real_open = os.open


def read_events(_fd, _size):
    if reads:
        return reads.pop(0)
    raise BlockingIOError(errno.EAGAIN, 'no data')


application = controller_test.ControllerTest()
failure = []


def check():
    try:
        assert application.button_widgets[0].has_css_class('controller-pressed')
        assert abs(application.axis_widgets[1].get_fraction() - 0.75) < 0.01
        assert application.button_map[0x130] == 0
    except Exception as error:
        failure.append(str(error))
    application.quit()
    return False


with mock.patch.object(controller_test, 'list_controllers', return_value=[{'name': 'Test pad', 'node': '/dev/null', 'transport': 'usb'}]), \
     mock.patch.object(controller_test, 'read_control_maps', return_value=({3: 1}, {0x130: 0})), \
     mock.patch.object(controller_test.os, 'open', side_effect=lambda *_args: real_open('/dev/null', os.O_RDONLY)), \
     mock.patch.object(controller_test.os, 'read', side_effect=read_events):
    GLib.timeout_add(600, check)
    application.run(None)
if failure:
    raise AssertionError(failure)
print('PASS: GTK controller test displays button and axis events')

#!/usr/bin/env python3
"""Stream general controller state as JSON lines for the native GTK view."""
import json
import os
import fcntl
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from controller_inventory import list_controllers
from joystick_events import apply_events, read_control_maps


def main():
    fd = None
    node = None
    buttons, axes = {}, {}
    axis_map, button_map = {}, {}
    remainder = b''
    pending = b''
    fcntl.fcntl(sys.stdin.fileno(), fcntl.F_SETFL,
                fcntl.fcntl(sys.stdin.fileno(), fcntl.F_GETFL) | os.O_NONBLOCK)
    while True:
        devices = list_controllers()
        try:
            incoming = os.read(sys.stdin.fileno(), 4096)
            if incoming:
                pending = (pending + incoming)[-8192:]
                while b'\n' in pending:
                    command, pending = pending.split(b'\n', 1)
                    requested = command.decode('utf-8', errors='replace')
                    if any(item['node'] == requested for item in devices) and requested != node:
                        if fd is not None:
                            os.close(fd)
                        node = requested
                        fd = None
                        buttons, axes, axis_map, button_map = {}, {}, {}, {}
                        remainder = b''
        except BlockingIOError:
            pass
        current = next((item for item in devices if item['node'] == node), None)
        if current is None:
            if fd is not None:
                os.close(fd)
            fd = None
            current = devices[0] if devices else None
            node = current['node'] if current else None
            buttons, axes, axis_map, button_map = {}, {}, {}, {}
            remainder = b''
        if current is not None and fd is None:
            try:
                fd = os.open(node, os.O_RDONLY | os.O_NONBLOCK | os.O_CLOEXEC)
                axis_map, button_map = read_control_maps(fd)
            except OSError:
                fd = None
        if fd is not None:
            try:
                while True:
                    data = os.read(fd, 1024)
                    if not data:
                        os.close(fd)
                        fd = None
                        break
                    remainder = apply_events(remainder + data, buttons, axes)
            except BlockingIOError:
                pass
            except OSError:
                os.close(fd)
                fd = None
        payload = {'devices': devices, 'selected': node, 'accessible': fd is not None,
                   'buttons': buttons, 'axes': axes,
                   'axis_map': axis_map, 'button_map': button_map}
        try:
            print(json.dumps(payload, ensure_ascii=False), flush=True)
        except BrokenPipeError:
            return
        time.sleep(0.2)


if __name__ == '__main__':
    main()

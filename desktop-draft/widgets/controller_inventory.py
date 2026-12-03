"""Discover Linux joystick devices without opening or modifying them."""
from pathlib import Path
import json
import re


def list_controllers(sys_class_input=Path('/sys/class/input')):
    """Return currently registered joystick devices, tolerating hot unplug races."""
    controllers = []
    try:
        entries = sorted(sys_class_input.iterdir(), key=lambda p: p.name)
    except OSError:
        return controllers
    for entry in entries:
        if not re.fullmatch(r'js[0-9]+', entry.name):
            continue
        try:
            device = entry / 'device'
            name = (device / 'name').read_text(encoding='utf-8', errors='replace').strip()
            if not name:
                continue
            try:
                bustype = (device / 'id' / 'bustype').read_text(encoding='ascii').strip().lower()
            except OSError:
                bustype = ''
            transport = {'0003': 'usb', '0005': 'bluetooth'}.get(bustype, 'other')
            controllers.append({'name': name, 'node': '/dev/input/' + entry.name,
                                'transport': transport})
        except OSError:
            # A device may disappear between enumeration and reading its name.
            continue
    return controllers


if __name__ == '__main__':
    print(json.dumps({'controllers': list_controllers()}, ensure_ascii=False))

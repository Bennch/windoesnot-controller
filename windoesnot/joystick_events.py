"""Read the Linux joystick event format for a non-grabbing live test."""
import fcntl
import struct

EVENT = struct.Struct('=IhBB')
BUTTON = 0x01
AXIS = 0x02
INITIAL = 0x80
JSIOCGAXMAP = 0x80406A32
JSIOCGBTNMAP = 0x84006A34
JSIOCGAXES = 0x80016A11


def read_control_maps(fd):
    """Map Linux ABS/BTN codes to joystick event indices for this device."""
    axis_map = bytearray(64)
    button_map = bytearray(1024)
    axis_count = bytearray(1)
    try:
        fcntl.ioctl(fd, JSIOCGAXES, axis_count, True)
        fcntl.ioctl(fd, JSIOCGAXMAP, axis_map, True)
        fcntl.ioctl(fd, JSIOCGBTNMAP, button_map, True)
    except OSError:
        return {}, {}
    axes = {code: index for index, code in reversed(list(enumerate(axis_map[:axis_count[0]])))}
    buttons = {code: index for index, code in reversed(list(enumerate(struct.unpack('=512H', button_map)))) if code}
    return axes, buttons


def apply_events(data, buttons, axes):
    """Apply a buffer of complete events. Return any trailing partial event."""
    end = len(data) - len(data) % EVENT.size
    for offset in range(0, end, EVENT.size):
        _time, value, kind, number = EVENT.unpack_from(data, offset)
        kind &= ~INITIAL
        if kind == BUTTON:
            buttons[number] = bool(value)
        elif kind == AXIS:
            axes[number] = value
    return data[end:]

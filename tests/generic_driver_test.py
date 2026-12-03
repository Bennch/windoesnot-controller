# End-to-end test of the generic evdev driver. Needs python-evdev, access to /dev/uinput and /dev/input.
# Start an isolated daemon first (never the system one):
#   gcc ... -DSHM_PATH=\"/dstx_test_shm\" -DDSTX_BASE_DIR=\"/tmp/dstx-test-etc\" -DDSTX_TEST_ALLOW_VIRTUAL -o /tmp/wdn-testd dstx/src/*.c(core) ; /tmp/wdn-testd --daemon &
import time, glob, sys
from evdev import UInput, InputDevice, ecodes as e, AbsInfo, list_devices

caps = {
    e.EV_KEY: [e.BTN_SOUTH, e.BTN_EAST, e.BTN_NORTH, e.BTN_WEST, e.BTN_TL, e.BTN_TR,
               e.BTN_SELECT, e.BTN_START, e.BTN_MODE, e.BTN_THUMBL, e.BTN_THUMBR],
    e.EV_ABS: [(e.ABS_X, AbsInfo(128, 0, 255, 0, 0, 0)), (e.ABS_Y, AbsInfo(128, 0, 255, 0, 0, 0)),
               (e.ABS_RX, AbsInfo(128, 0, 255, 0, 0, 0)), (e.ABS_RY, AbsInfo(128, 0, 255, 0, 0, 0)),
               (e.ABS_Z, AbsInfo(0, 0, 255, 0, 0, 0)), (e.ABS_RZ, AbsInfo(0, 0, 255, 0, 0, 0)),
               (e.ABS_HAT0X, AbsInfo(0, -1, 1, 0, 0, 0)), (e.ABS_HAT0Y, AbsInfo(0, -1, 1, 0, 0, 0))],
}
fake = UInput(caps, name='WDN Fake Pad', vendor=0x1234, product=0x5678, bustype=3)
time.sleep(2.5)   # daemon hotplug + virtual pad creation

out = None
for path in list_devices():
    d = InputDevice(path)
    if d.name.startswith('DSTX Virtual Xpad'):
        print('virtual pads:', d.name, path)
        out = d if out is None or d.name > out.name else out
if out is None:
    print('FAIL: no virtual pad'); sys.exit(1)
print('using', out.name)

def drain():
    got = {}
    while True:
        ev = out.read_one()
        if ev is None: break
        if ev.type in (e.EV_KEY, e.EV_ABS): got[(ev.type, ev.code)] = ev.value
    return got

def send(t, c, v):
    fake.write(t, c, v); fake.syn(); time.sleep(0.3)

drain()
checks = []
def check(name, cond, got):
    checks.append(cond); print(('PASS ' if cond else 'FAIL ') + name, got)

send(e.EV_KEY, e.BTN_SOUTH, 1); g = drain(); check('A -> BTN_SOUTH', g.get((e.EV_KEY, e.BTN_SOUTH)) == 1, g); send(e.EV_KEY, e.BTN_SOUTH, 0); drain()
send(e.EV_KEY, e.BTN_NORTH, 1); g = drain(); check('X(0x133) -> BTN_NORTH', g.get((e.EV_KEY, e.BTN_NORTH)) == 1 and (e.EV_KEY, e.BTN_WEST) not in g, g); send(e.EV_KEY, e.BTN_NORTH, 0); drain()
send(e.EV_KEY, e.BTN_WEST, 1); g = drain(); check('Y(0x134) -> BTN_WEST', g.get((e.EV_KEY, e.BTN_WEST)) == 1 and (e.EV_KEY, e.BTN_NORTH) not in g, g); send(e.EV_KEY, e.BTN_WEST, 0); drain()
send(e.EV_KEY, e.BTN_TL, 1); g = drain(); check('LB -> BTN_TL', g.get((e.EV_KEY, e.BTN_TL)) == 1, g); send(e.EV_KEY, e.BTN_TL, 0); drain()
send(e.EV_ABS, e.ABS_X, 255); g = drain(); v = g.get((e.EV_ABS, e.ABS_X)); check('stick 0..255 max -> ~+32767', v is not None and v > 32000, g)
send(e.EV_ABS, e.ABS_X, 0); g = drain(); v = g.get((e.EV_ABS, e.ABS_X)); check('stick 0..255 min -> ~-32768', v is not None and v < -32000, g)
send(e.EV_ABS, e.ABS_X, 128); drain()
send(e.EV_ABS, e.ABS_RZ, 255); g = drain(); v = g.get((e.EV_ABS, e.ABS_RZ)); check('RT axis full -> ~255', v is not None and v > 240, g)
send(e.EV_ABS, e.ABS_RZ, 0); drain()
send(e.EV_ABS, e.ABS_HAT0Y, -1); g = drain(); check('dpad up -> HAT0Y -1', g.get((e.EV_ABS, e.ABS_HAT0Y)) == -1, g)
send(e.EV_ABS, e.ABS_HAT0Y, 0); drain()
print('RESULT', 'ALL PASS' if all(checks) else 'FAILURES', sum(checks), '/', len(checks))
fake.close()

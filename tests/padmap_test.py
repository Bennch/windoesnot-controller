# End-to-end test of the per-device mapping table (padmap) of the generic evdev driver.
# Needs python-evdev and /dev/uinput. Never run it against the system daemon:
#   1. build an isolated daemon with its own shared memory and config dir, e.g.
#        gcc -D_GNU_SOURCE -pthread -DSHM_PATH=\"/dstx_test_shm\" -DDSTX_BASE_DIR=\"$ETC\" \
#            -DDSTX_TEST_ALLOW_VIRTUAL -I/usr/include/dbus-1.0 -I/usr/lib/dbus-1.0/include \
#            dstx/src/{axes,commands,daemon,display,drivers,keys,led,main,nsw,output,settings,uhid,ui,utils}.c \
#            -o wdn-testd -lz -lrt -lpthread -lm -lcjson
#   2. build the helper that talks to that shared memory (see SHMTOOL below)
#   3. ./wdn-testd --daemon &   then:  python3 tests/padmap_test.py <shmtool> <etc dir>
import os, subprocess, sys, time
from evdev import UInput, InputDevice, ecodes as e, AbsInfo, list_devices

SHMTOOL = sys.argv[1]
ETC = sys.argv[2]
VID, PID = 0x2345, 0x6789

# A pad as bad as the real ones: joystick-range button codes, sticks on X/Y/Z/RZ, hat d-pad
BUTTONS = [e.BTN_TRIGGER, e.BTN_THUMB, e.BTN_THUMB2, e.BTN_TOP, e.BTN_TOP2, e.BTN_PINKIE,
           e.BTN_BASE, e.BTN_BASE2, e.BTN_BASE3, e.BTN_BASE4]
caps = {
    e.EV_KEY: BUTTONS,
    e.EV_ABS: [(e.ABS_X, AbsInfo(128, 0, 255, 0, 0, 0)), (e.ABS_Y, AbsInfo(128, 0, 255, 0, 0, 0)),
               (e.ABS_Z, AbsInfo(128, 0, 255, 0, 0, 0)), (e.ABS_RZ, AbsInfo(128, 0, 255, 0, 0, 0)),
               (e.ABS_HAT0X, AbsInfo(0, -1, 1, 0, 0, 0)), (e.ABS_HAT0Y, AbsInfo(0, -1, 1, 0, 0, 0))],
}

def tool(*a):
    return subprocess.run([SHMTOOL, *a], capture_output=True, text=True).stdout

def raw():
    seq, kind, code, d = map(int, tool('raw', SLOT).split())
    return seq, kind, code, d

def new_pad():
    return UInput(caps, name='WDN Padmap Fake', vendor=VID, product=PID, bustype=3)

def find_slot():
    # the slot whose daemon-side device is our fake pad: press a button, see whose raw_seq moves
    for s in range(4):
        if tool('connected', str(s)).strip() != '1':
            continue
        before = int(tool('raw', str(s)).split()[0])
        fake.write(e.EV_KEY, e.BTN_BASE4, 1); fake.syn(); time.sleep(0.3)
        fake.write(e.EV_KEY, e.BTN_BASE4, 0); fake.syn(); time.sleep(0.2)
        if int(tool('raw', str(s)).split()[0]) != before:
            return str(s)
    return None

checks = []
def check(name, cond, got=''):
    checks.append(bool(cond)); print(('PASS ' if cond else 'FAIL ') + name, got)

fake = new_pad()
time.sleep(2.5)
SLOT = find_slot()
if SLOT is None:
    print('FAIL: daemon did not pick up the fake pad'); sys.exit(1)
print('fake pad is slot', SLOT)

def virtual_pad():
    best = None
    for path in list_devices():
        d = InputDevice(path)
        if d.name.startswith('DSTX Virtual Xpad'):
            best = d if best is None or path > best.path else best
    return best
out = virtual_pad()

def drain():
    got = {}
    while out.read_one() is not None:
        pass
    return got

def press(t, c, v):
    fake.write(t, c, v); fake.syn(); time.sleep(0.3)

def read_events():
    got = {}
    while True:
        ev = out.read_one()
        if ev is None: break
        if ev.type in (e.EV_KEY, e.EV_ABS): got[(ev.type, ev.code)] = ev.value
    return got

# ---- 1. raw event reporting ----
s0 = raw()[0]
press(e.EV_KEY, e.BTN_TRIGGER, 1); press(e.EV_KEY, e.BTN_TRIGGER, 0)
seq, kind, code, d = raw()
check('raw: button press reported', seq > s0 and kind == 1 and code == e.BTN_TRIGGER, (seq, kind, code, d))
press(e.EV_ABS, e.ABS_X, 255); press(e.EV_ABS, e.ABS_X, 128)
seq, kind, code, d = raw()
check('raw: axis +side reported', kind == 2 and code == e.ABS_X and d == 1, (seq, kind, code, d))
press(e.EV_ABS, e.ABS_Y, 0); press(e.EV_ABS, e.ABS_Y, 128)
seq, kind, code, d = raw()
check('raw: axis -side reported', kind == 2 and code == e.ABS_Y and d == 2, (seq, kind, code, d))
s1 = raw()[0]
press(e.EV_ABS, e.ABS_X, 150); press(e.EV_ABS, e.ABS_X, 128)   # small wobble stays quiet
check('raw: small stick wobble is not reported', raw()[0] == s1, raw())

# ---- 2. apply a mapping ----
# BTN_TRIGGER -> B (phy 1), BTN_THUMB -> A (phy 0), hat left -> d-pad left (phy 16),
# ABS_Z is the right stick X (reversed), ABS_RZ the right stick Y
mapping = ("# test\nkey %d 1\nkey %d 0\nabs %d -1 16\naxis %d rx inv\naxis %d ry\n"
           % (e.BTN_TRIGGER, e.BTN_THUMB, e.ABS_HAT0X, e.ABS_Z, e.ABS_RZ))
gen0 = int(tool('get', SLOT).split('|')[0])
tool('set', SLOT, mapping); time.sleep(0.6)
check('map: generation counter bumped', int(tool('get', SLOT).split('|')[0]) == gen0 + 1, tool('get', SLOT)[:20])
path = os.path.join(ETC, 'padmaps', '%04x_%04x.map' % (VID, PID))
check('map: stored per vendor/product', os.path.exists(path) and 'key %d 1' % e.BTN_TRIGGER in open(path).read(), path)

drain()
press(e.EV_KEY, e.BTN_TRIGGER, 1); g = read_events(); press(e.EV_KEY, e.BTN_TRIGGER, 0); drain()
check('map: BTN_TRIGGER now acts as B (BTN_EAST)', g.get((e.EV_KEY, e.BTN_EAST)) == 1 and (e.EV_KEY, e.BTN_SOUTH) not in g, g)
press(e.EV_KEY, e.BTN_THUMB, 1); g = read_events(); press(e.EV_KEY, e.BTN_THUMB, 0); drain()
check('map: BTN_THUMB now acts as A (BTN_SOUTH)', g.get((e.EV_KEY, e.BTN_SOUTH)) == 1, g)
press(e.EV_KEY, e.BTN_BASE, 1); g = read_events(); press(e.EV_KEY, e.BTN_BASE, 0); drain()
check('map: unmapped button does nothing', not [k for k in g if k[0] == e.EV_KEY], g)
press(e.EV_ABS, e.ABS_HAT0X, -1); g = read_events(); press(e.EV_ABS, e.ABS_HAT0X, 0); drain()
check('map: hat left acts as d-pad left', g.get((e.EV_ABS, e.ABS_HAT0X)) == -1, g)
press(e.EV_ABS, e.ABS_Z, 255); g = read_events(); press(e.EV_ABS, e.ABS_Z, 128); drain()
v = g.get((e.EV_ABS, e.ABS_RX))
check('map: reversed axis -> right stick X moves negative', v is not None and v < -30000, g)
press(e.EV_ABS, e.ABS_X, 255); g = read_events(); press(e.EV_ABS, e.ABS_X, 128); drain()
check('map: stick without a role stays silent', (e.EV_ABS, e.ABS_X) not in g and (e.EV_ABS, e.ABS_RX) not in g, g)

# ---- 3. a replugged pad loads the stored mapping ----
fake.close(); time.sleep(2.0)
fake = new_pad(); time.sleep(2.5)
SLOT = find_slot() or SLOT
out = virtual_pad(); drain()
press(e.EV_KEY, e.BTN_TRIGGER, 1); g = read_events(); press(e.EV_KEY, e.BTN_TRIGGER, 0); drain()
check('persist: mapping survives replug', g.get((e.EV_KEY, e.BTN_EAST)) == 1, g)

# ---- 4. invalid input is rejected, the old mapping stays ----
tool('set', SLOT, 'key 99999 1\n'); time.sleep(0.5)
drain()
press(e.EV_KEY, e.BTN_TRIGGER, 1); g = read_events(); press(e.EV_KEY, e.BTN_TRIGGER, 0); drain()
check('invalid: bad table rejected, previous mapping kept', g.get((e.EV_KEY, e.BTN_EAST)) == 1, g)

# ---- 5. clear restores the defaults and deletes the file ----
tool('clear', SLOT); time.sleep(0.6)
check('clear: file removed', not os.path.exists(path), path)
drain()
press(e.EV_ABS, e.ABS_X, 255); g = read_events(); press(e.EV_ABS, e.ABS_X, 128); drain()
check('clear: default stick handling is back', (e.EV_ABS, e.ABS_X) in g, g)

print('RESULT', 'ALL PASS' if all(checks) else 'FAILURES', sum(checks), '/', len(checks))
fake.close()
sys.exit(0 if all(checks) else 1)

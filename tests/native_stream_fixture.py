import json
import time

print(json.dumps({'devices': [{'name': 'Fixture Controller', 'node': '/dev/input/js0', 'transport': 'bluetooth'}],
                  'selected': '/dev/input/js0', 'accessible': True,
                  'buttons': {'0': True}, 'axes': {'0': 16384},
                  'axis_map': {'0': 0}, 'button_map': {'304': 0}}), flush=True)
time.sleep(5)

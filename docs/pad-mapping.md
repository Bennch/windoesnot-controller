# Mapping wizard for generic (no-name) gamepads

Pads that the daemon does not drive natively (anything but DualShock 4, DualSense and Switch Pro) are
handled by the generic evdev driver. Their buttons are often numbered differently from an Xbox pad
("B" is the bottom button). The **Map** button in the header opens a wizard that fixes this per device:

1. Pick the layout your pad copies at the top: **Xbox**, **PlayStation** or **Nintendo** (preselected from
   the pad's name). Only the drawing and the names change (A/B/X/Y, Cross/Circle/Square/Triangle, B/A/Y/X,
   LB/L1/L, LT/L2/ZL, Back/Share/Minus ...); the positions are the same, so a button always lands on the
   same place of the emulated pad. The choice is stored with the table (`# layout ps`).
   The template pad on the left blinks the next target (face buttons, shoulders, triggers, the three small
   buttons, stick clicks, D-pad, both sticks).
2. Press the button you want to use for it on your pad. It is applied at once, so the pad on the right
   shows the result live. *Skip* leaves a target unassigned, *Back* redoes the previous one.
3. The table is stored by the daemon per USB vendor/product in `/etc/dstx/padmaps/VVVV_PPPP.map` and
   loaded whenever the pad is plugged in. Cancelling restores the previous table.

## Table format

One entry per line, `#` starts a comment (the wizard writes `# layout xbox|ps|nintendo` as one):

    key  <evdev code> <phy>                 button -> PHY_BTN_* index (see README keybind table)
    abs  <abs code> <+1|-1> <phy>           one side of an axis acts as a button (hat d-pad, ...)
    axis <abs code> <lx|ly|rx|ry|lt|rt> [inv]   analog stick / trigger role, `inv` reverses it

While a table is active it replaces the built-in defaults: only listed inputs do anything. The existing
keybind layer (`dstx <slot> keybind ...`) still works on top of it.

## D-Bus (bridge)

| Method | Signature | |
| --- | --- | --- |
| `GetRawInput(slot)` | `y -> (u y q y)` | last raw event: sequence, kind (1 button, 2 axis), code, side (1 +, 2 -) |
| `GetPadMap(slot)` | `y -> (s u)` | active table and a counter that grows with every change |
| `SetPadMap(slot, text)` | `y s` | apply and store a table |
| `ClearPadMap(slot)` | `y` | back to the defaults, deletes the stored table |

## Tests

`tests/padmap_test.py` runs against an isolated daemon (own shared memory and config directory, see the
header of the file) and covers raw reporting, mapping, persistence, invalid tables and reset.

/*
 * pad-mapping-dialog.vala - Guided button assignment for generic (no-name) gamepads
 *
 * Copyright (C) 2026 WinDoesNot
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * RESPONSIBILITIES:
 * - Walk the user through every button/stick of an Xbox pad, one at a time
 * - Left: the template pad with the current target blinking; right: the connected
 *   pad, live, so every assignment can be checked right away
 * - Read the raw input the daemon reports (GetRawInput) and build the per-device
 *   mapping table; every step is applied at once, the daemon stores it per vendor/product
 * - Restore the previous mapping when the dialog is cancelled
 */

using Gtk;
using Adw;
using Dstx.Core;
using Dstx.Models;
using Dstx.ViewModels;

namespace Dstx.Widgets {
    public class PadMappingDialog : Adw.Window {
        private enum StepKind { BUTTON, TRIGGER, DPAD, STICK }

        private class Step {
            public string title;
            public string hint;
            public string? prompt = null;     // full instruction; default is "Press <title> ..." 
            public StepKind kind;
            public int phy;       // PHY_BTN_* index (buttons, triggers, d-pad)
            public int role;      // stick/trigger axis role: 0 lx, 1 ly, 2 rx, 3 ry, 4 lt, 5 rt
            public string? lines = null;      // mapping lines created by this step (null = skipped)
            public string? summary = null;    // short text of what was assigned

            public Step(string title, string hint, StepKind kind, int phy, int role) {
                this.title = title;
                this.hint = hint;
                this.kind = kind;
                this.phy = phy;
                this.role = role;
            }
        }

        private const string[] ROLE_NAMES = { "lx", "ly", "rx", "ry", "lt", "rt" };
        private const string[] ABS_NAMES = { "X", "Y", "Z", "RX", "RY", "RZ", "THROTTLE", "RUDDER" };

        private unowned Gtk.Window parent_window;
        private DBusClient dbus_client;
        private Controller controller;
        private uint8 slot;

        private Step[] steps;
        private int index = 0;
        private bool finished = false;
        private string original_map = "";
        private string last_assignment = "";

        private uint32 last_seq = 0;
        private bool seq_primed = false;
        private bool polling = false;
        private uint poll_id = 0;
        private uint blink_id = 0;
        private bool blink_on = false;

        private Controller template_controller;
        private ControllerViewModel template_vm;
        private Gtk.Label prompt_label;
        private Gtk.Label hint_label;
        private Gtk.Label detected_label;
        private Gtk.ProgressBar progress;
        private Gtk.Label step_counter;
        private Gtk.Button back_button;
        private Gtk.Button skip_button;
        private Gtk.Button cancel_button;
        private Gtk.Button done_button;

        public PadMappingDialog(Gtk.Window parent, DBusClient dbus_client, Controller controller,
                                ControllerViewModel live_view_model) {
            Object(
                title: _("Map Controller"),
                transient_for: parent,
                modal: true,
                default_width: 980,
                default_height: 760
            );
            this.parent_window = parent;
            this.dbus_client = dbus_client;
            this.controller = controller;
            this.slot = (uint8) controller.slot;

            build_steps();
            build_ui(live_view_model);
            show_step();

            close_request.connect(() => {
                if (!finished && index < steps.length) restore_original.begin();
                stop_timers();
                return false;
            });

            start.begin();
        }

        // ==================== STEPS ====================

        private void build_steps() {
            steps = {
                new Step("A", _("bottom face button"), StepKind.BUTTON, 0, -1),
                new Step("B", _("right face button"), StepKind.BUTTON, 1, -1),
                new Step("X", _("left face button"), StepKind.BUTTON, 2, -1),
                new Step("Y", _("top face button"), StepKind.BUTTON, 3, -1),
                new Step("LB", _("upper left shoulder button (bumper)"), StepKind.BUTTON, 4, -1),
                new Step("RB", _("upper right shoulder button (bumper)"), StepKind.BUTTON, 5, -1),
                new Step("LT", _("lower left shoulder button (trigger)"), StepKind.TRIGGER, 6, 4),
                new Step("RT", _("lower right shoulder button (trigger)"), StepKind.TRIGGER, 7, 5),
                new Step(_("Back"), _("small button left of the middle"), StepKind.BUTTON, 8, -1),
                new Step(_("Start"), _("small button right of the middle"), StepKind.BUTTON, 9, -1),
                new Step(_("Home"), _("centre button"), StepKind.BUTTON, 12, -1),
                new Step(_("Left stick click"), _("press the left stick down"), StepKind.BUTTON, 10, -1),
                new Step(_("Right stick click"), _("press the right stick down"), StepKind.BUTTON, 11, -1),
                new Step(_("D-Pad Up"), _("direction pad"), StepKind.DPAD, 14, -1),
                new Step(_("D-Pad Down"), _("direction pad"), StepKind.DPAD, 15, -1),
                new Step(_("D-Pad Left"), _("direction pad"), StepKind.DPAD, 16, -1),
                new Step(_("D-Pad Right"), _("direction pad"), StepKind.DPAD, 17, -1),
                stick_step(_("Left stick: right"), _("Push the left stick to the right"), 0),
                stick_step(_("Left stick: down"), _("Push the left stick down"), 1),
                stick_step(_("Right stick: right"), _("Push the right stick to the right"), 2),
                stick_step(_("Right stick: down"), _("Push the right stick down"), 3)
            };
        }

        private Step stick_step(string title, string prompt, int role) {
            var step = new Step(title, _("as far as it goes"), StepKind.STICK, -1, role);
            step.prompt = prompt;
            return step;
        }

        // ==================== UI ====================

        private void build_ui(ControllerViewModel live_view_model) {
            template_controller = new Controller(99);
            template_controller.controller_type = ControllerType.NSW_PRO;
            template_controller.connected = true;
            template_controller.emulate_active = true;
            for (int i = 0; i < 18; i++) template_controller.keymap[i] = (uint8) (i + 1);
            template_vm = new ControllerViewModel();
            template_vm.bind(template_controller);

            var template_widget = new NswWidget(template_vm);
            template_widget.use_xbox_labels = true;
            template_widget.hexpand = true;
            template_widget.vexpand = true;
            var live_widget = new NswWidget(live_view_model);
            live_widget.use_xbox_labels = true;
            live_widget.hexpand = true;
            live_widget.vexpand = true;

            prompt_label = new Gtk.Label("");
            prompt_label.add_css_class("title-1");
            prompt_label.wrap = true;
            prompt_label.justify = Gtk.Justification.CENTER;
            hint_label = new Gtk.Label("");
            hint_label.add_css_class("dim-label");
            hint_label.wrap = true;
            hint_label.justify = Gtk.Justification.CENTER;
            detected_label = new Gtk.Label("");
            detected_label.add_css_class("caption");
            detected_label.wrap = true;
            detected_label.justify = Gtk.Justification.CENTER;

            var columns = new Gtk.Box(Gtk.Orientation.HORIZONTAL, 18);
            columns.homogeneous = true;
            columns.vexpand = true;
            columns.append(column(_("Template (Xbox)"), template_widget));
            columns.append(column(_("Your controller"), live_widget));

            progress = new Gtk.ProgressBar();
            step_counter = new Gtk.Label("");
            step_counter.add_css_class("caption");

            back_button = new Gtk.Button.with_label(_("Back"));
            back_button.clicked.connect(go_back);
            skip_button = new Gtk.Button.with_label(_("Skip"));
            skip_button.clicked.connect(() => {
                steps[index].lines = null;
                steps[index].summary = null;
                advance();
            });
            cancel_button = new Gtk.Button.with_label(_("Cancel"));
            cancel_button.clicked.connect(() => { close(); });
            done_button = new Gtk.Button.with_label(_("Done"));
            done_button.add_css_class("suggested-action");
            done_button.visible = false;
            done_button.clicked.connect(() => {
                finished = true;
                close();
            });

            var spacer = new Gtk.Box(Gtk.Orientation.HORIZONTAL, 0);
            spacer.hexpand = true;
            var buttons = new Gtk.Box(Gtk.Orientation.HORIZONTAL, 8);
            buttons.append(back_button);
            buttons.append(skip_button);
            buttons.append(spacer);
            buttons.append(cancel_button);
            buttons.append(done_button);

            var content = new Gtk.Box(Gtk.Orientation.VERTICAL, 10);
            content.margin_top = 12;
            content.margin_bottom = 18;
            content.margin_start = 24;
            content.margin_end = 24;
            content.append(prompt_label);
            content.append(hint_label);
            content.append(columns);
            content.append(detected_label);
            content.append(progress);
            content.append(step_counter);
            content.append(buttons);

            var toolbar = new Adw.ToolbarView();
            toolbar.add_top_bar(new Adw.HeaderBar());
            toolbar.set_content(content);
            set_content(toolbar);
        }

        private Gtk.Widget column(string title, Gtk.Widget widget) {
            var box = new Gtk.Box(Gtk.Orientation.VERTICAL, 6);
            var label = new Gtk.Label(title);
            label.add_css_class("heading");
            box.append(label);
            box.append(widget);
            return box;
        }

        private void show_step() {
            int total = steps.length;
            if (index >= total) {
                prompt_label.label = _("All done");
                hint_label.label = _("Try your buttons on the right. The assignment is saved for this controller.");
                detected_label.label = "";
                apply_map.begin();
                progress.fraction = 1.0;
                step_counter.label = "";
                back_button.sensitive = true;
                skip_button.visible = false;
                cancel_button.visible = false;
                done_button.visible = true;
                clear_template();
                return;
            }
            var step = steps[index];
            prompt_label.label = step.prompt ?? _("Press %s on your controller").printf(step.title);
            hint_label.label = step.hint;
            detected_label.label = last_assignment;
            progress.fraction = (double) index / total;
            step_counter.label = _("Step %d of %d").printf(index + 1, total);
            back_button.sensitive = index > 0;
            skip_button.visible = true;
            cancel_button.visible = true;
            done_button.visible = false;
            blink_on = true;
            update_template();
        }

        // ==================== TEMPLATE HIGHLIGHT ====================

        private void set_template_button(int phy, bool on) {
            switch (phy) {
                case 0: template_controller.cross = on; break;
                case 1: template_controller.circle = on; break;
                case 2: template_controller.square = on; break;
                case 3: template_controller.triangle = on; break;
                case 4: template_controller.l1 = on; break;
                case 5: template_controller.r1 = on; break;
                case 6: template_controller.l2 = on; template_controller.lt = on ? 32767 : 0; break;
                case 7: template_controller.r2 = on; template_controller.rt = on ? 32767 : 0; break;
                case 8: template_controller.share = on; break;
                case 9: template_controller.options = on; break;
                case 10: template_controller.l3 = on; break;
                case 11: template_controller.r3 = on; break;
                case 12: template_controller.ps = on; break;
                case 14: template_controller.dpad_up = on; break;
                case 15: template_controller.dpad_down = on; break;
                case 16: template_controller.dpad_left = on; break;
                case 17: template_controller.dpad_right = on; break;
            }
        }

        private void clear_template() {
            for (int i = 0; i < 18; i++) set_template_button(i, false);
            template_controller.lx = template_controller.ly = 0;
            template_controller.rx = template_controller.ry = 0;
        }

        private void update_template() {
            clear_template();
            if (index >= steps.length) return;
            var step = steps[index];
            if (step.kind == StepKind.STICK) {
                int16 v = blink_on ? 32767 : 0;
                switch (step.role) {
                    case 0: template_controller.lx = v; break;
                    case 1: template_controller.ly = v; break;
                    case 2: template_controller.rx = v; break;
                    case 3: template_controller.ry = v; break;
                }
            } else {
                set_template_button(step.phy, blink_on);
            }
        }

        // ==================== RAW INPUT ====================

        private async void start() {
            try {
                uint32 gen;
                // The new table is applied once all steps are done; until then the pad on the
                // right keeps reacting as before, so every press is visible.
                original_map = yield dbus_client.get_pad_map(slot, out gen);
            } catch (Error e) {
                warning("PadMappingDialog: %s", e.message);
            }
            poll_id = Timeout.add(60, () => { poll.begin(); return Source.CONTINUE; });
            blink_id = Timeout.add(450, () => {
                blink_on = !blink_on;
                update_template();
                return Source.CONTINUE;
            });
        }

        private void stop_timers() {
            if (poll_id != 0) { Source.remove(poll_id); poll_id = 0; }
            if (blink_id != 0) { Source.remove(blink_id); blink_id = 0; }
        }

        private async void poll() {
            if (polling || index >= steps.length) return;
            polling = true;
            try {
                uint32 seq; uint8 kind; uint16 code; uint8 dir;
                yield dbus_client.get_raw_input(slot, out seq, out kind, out code, out dir);
                if (!seq_primed) {
                    last_seq = seq;       // ignore everything that happened before the dialog opened
                    seq_primed = true;
                } else if (seq != last_seq) {
                    last_seq = seq;
                    handle_raw(kind, code, dir);
                }
            } catch (Error e) {
                // transient D-Bus errors are fine while the daemon restarts
            }
            polling = false;
        }

        private string axis_name(uint16 code) {
            if (code == 16) return "Hat X";
            if (code == 17) return "Hat Y";
            if (code < ABS_NAMES.length) return ABS_NAMES[code];
            return "%u".printf(code);
        }

        private string raw_text(uint8 kind, uint16 code, uint8 dir) {
            if (kind != 2) return _("button %u").printf(code);
            return _("axis %s").printf(axis_name(code) + (dir == 2 ? "−" : "+"));
        }

        private void handle_raw(uint8 kind, uint16 code, uint8 dir) {
            var step = steps[index];
            detected_label.label = _("Detected: %s").printf(raw_text(kind, code, dir));
            string line;
            string summary;
            string probe;

            bool axis = (kind == 2);
            int sign = (dir == 2) ? -1 : 1;
            bool allow_axis = (step.kind != StepKind.BUTTON);

            if (step.kind == StepKind.STICK) {
                if (!axis) { detected_label.label = _("That was a button – please move the stick."); return; }
                line = "axis %u %s%s".printf(code, ROLE_NAMES[step.role], sign < 0 ? " inv" : "");
                probe = "axis %u".printf(code);
                summary = _("axis %s").printf(axis_name(code));
            } else if (!axis) {
                line = "key %u %d".printf(code, step.phy);
                probe = "key %u".printf(code);
                summary = _("button %u").printf(code);
            } else if (!allow_axis) {
                detected_label.label = _("That was a stick or axis – please press a button.");
                return;
            } else if (step.kind == StepKind.TRIGGER) {
                line = "axis %u %s%s".printf(code, ROLE_NAMES[step.role], sign < 0 ? " inv" : "");
                probe = "axis %u".printf(code);
                summary = _("axis %s").printf(axis_name(code));
            } else {
                line = "abs %u %d %d".printf(code, sign, step.phy);
                probe = "abs %u %d".printf(code, sign);
                summary = _("axis %s").printf(axis_name(code));
            }

            // An input can only do one job. Axis roles and buttons are tracked by their key.
            string? clash = null;
            for (int i = 0; i < steps.length && clash == null; i++) {
                if (i == index || steps[i].lines == null) continue;
                foreach (var l in steps[i].lines.split("\n")) {
                    if (l.has_prefix(probe + " ") || l == probe) { clash = steps[i].title; break; }
                }
            }
            if (clash != null) {
                detected_label.label = _("Already used for %s – press a different one.").printf(clash);
                return;
            }

            step.lines = line;
            step.summary = summary;
            last_assignment = _("%s = %s").printf(step.title, summary);
            advance();
        }

        private string build_map() {
            var sb = new StringBuilder("# mapping wizard\n");
            foreach (var s in steps) {
                if (s.lines != null) sb.append(s.lines).append("\n");
            }
            return sb.str;
        }

        private async void apply_map() {
            try {
                yield dbus_client.set_pad_map(slot, build_map());
            } catch (Error e) {
                warning("PadMappingDialog: set_pad_map failed: %s", e.message);
            }
        }

        private void advance() {
            index++;
            show_step();
        }

        private void go_back() {
            if (index == 0) return;
            index--;
            steps[index].lines = null;
            steps[index].summary = null;
            last_assignment = "";
            skip_button.visible = true;
            show_step();
        }

        private async void restore_original() {
            try {
                if (original_map.strip() == "") yield dbus_client.clear_pad_map(slot);
                else yield dbus_client.set_pad_map(slot, original_map);
            } catch (Error e) {
                warning("PadMappingDialog: could not restore mapping: %s", e.message);
            }
        }
    }
}

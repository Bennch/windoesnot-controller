/* Generic joystick view for WinDoesNot Controller. GPL-3.0-or-later. */
using Gtk;

namespace Dstx.Widgets {
    public class GenericControllerView : Gtk.Box {
        private Gtk.Label device_label;
        private Gtk.Label controls_label;
        private Gtk.DropDown device_select;
        private string[] device_nodes = {};
        private string device_signature = "";
        private bool updating_select = false;
        private Gtk.Widget drawing;
        private Dstx.Models.Controller input_model;
        private Dstx.ViewModels.ControllerViewModel input_view_model;
        public signal void inventory_changed(Json.Array devices);
        public signal void selected_device_changed(string name, string transport, bool accessible);
        private Subprocess? process;
        private DataInputStream? stream;
        private Json.Object? state;
        public signal void retry_service();
        public signal void show_dstx();
        public bool dstx_available { get; set; default = false; }

        public GenericControllerView() {
            Object(orientation: Gtk.Orientation.VERTICAL, spacing: 12);
            set_margin_top(18);
            set_margin_bottom(18);
            set_margin_start(24);
            set_margin_end(24);
            var header = new Adw.HeaderBar();
            header.title_widget = new Adw.WindowTitle("WinDoesNot Controller", "");
            var retry = new Gtk.Button.with_label(_("Retry service"));
            retry.clicked.connect(() => retry_service());
            header.pack_end(retry);
            var dstx_button = new Gtk.Button.with_label(_("Controller settings"));
            dstx_button.clicked.connect(() => show_dstx());
            bind_property("dstx-available", dstx_button, "visible", BindingFlags.SYNC_CREATE);
            header.pack_start(dstx_button);
            header.visible = false;
            device_select = new Gtk.DropDown(null, null);
            device_select.notify["selected"].connect(() => {
                if (updating_select || process == null) return;
                uint selected = device_select.selected;
                if (selected >= device_nodes.length) return;
                try {
                    string command = device_nodes[selected] + "\n";
                    process.get_stdin_pipe().write_all(command.data, null);
                } catch (Error e) { warning("Controller selection: %s", e.message); }
            });
            device_select.visible = false;
            device_label = new Gtk.Label(_("No controller connected"));
            device_label.add_css_class("title-2");
            append(device_label);
            input_model = new Dstx.Models.Controller(0);
            input_model.connected = true;
            input_model.controller_type = Dstx.Models.ControllerType.NSW_PRO;
            uint8[] identity = new uint8[18];
            for (int i = 0; i < identity.length; i++) identity[i] = (uint8)(i + 1);
            input_model.keymap = identity;
            input_view_model = new Dstx.ViewModels.ControllerViewModel();
            input_view_model.bind(input_model);
            var renderer = new NswWidget(input_view_model);
            renderer.use_xbox_labels = true;
            drawing = renderer;
            drawing.set_size_request(400, 350);
            drawing.set_vexpand(true);
            append(drawing);
            controls_label = new Gtk.Label("");
            controls_label.set_wrap(true);
            controls_label.add_css_class("dim-label");
            append(controls_label);
            start_stream();
        }

        private void start_stream() {
            string? path = Environment.get_variable("WINDOESNOT_CONTROLLER_STREAM");
            if (path == null || path == "") path = "/usr/lib/windoesnot/controller/controller_stream.py";
            try {
                process = new Subprocess.newv({"/usr/bin/python3", "-I", path}, SubprocessFlags.STDOUT_PIPE | SubprocessFlags.STDIN_PIPE);
                stream = new DataInputStream(process.get_stdout_pipe());
                read_next.begin();
            } catch (Error e) { controls_label.set_text(e.message); }
        }

        private async void read_next() {
            while (stream != null) {
                try {
                    size_t length;
                    string? line = yield stream.read_line_async(Priority.DEFAULT, null, out length);
                    if (line == null) break;
                    var parser = new Json.Parser();
                    parser.load_from_data(line, (ssize_t)length);
                    state = parser.get_root().get_object();
                    var devices = state.get_array_member("devices");
                    var names = new Gtk.StringList(null);
                    string[] nodes = {};
                    var signature = new StringBuilder();
                    for (uint i = 0; i < devices.get_length(); i++) {
                        var device = devices.get_object_element(i);
                        string name = device.get_string_member("name");
                        string node = device.get_string_member("node");
                        names.append(name);
                        nodes += node;
                        signature.append(name); signature.append("\n"); signature.append(node); signature.append("\n");
                    }
                    if (device_signature != signature.str) {
                        updating_select = true;
                        device_nodes = nodes;
                        device_select.model = names;
                        device_signature = signature.str;
                        message("Generic controller list updated: %u device(s)", devices.get_length());
                        updating_select = false;
                        inventory_changed(devices);
                    }
                    if (devices.get_length() > 0) {
                        string selected_node = state.get_string_member("selected");
                        for (uint i = 0; i < devices.get_length(); i++) {
                            var device = devices.get_object_element(i);
                            if (device.get_string_member("node") != selected_node) continue;
                            updating_select = true; device_select.selected = i; updating_select = false;
                            device_label.set_text(device.get_string_member("name"));
                            selected_device_changed(device.get_string_member("name"), device.get_string_member("transport"), state.get_boolean_member("accessible"));
                            break;
                        }
                        controls_label.set_text(state.get_boolean_member("accessible") ? raw_values(state) :
                            _("Controller detected; input access is unavailable"));
                    } else {
                        device_label.set_text(_("No controller connected"));
                        controls_label.set_text("");
                    }
                    update_render_model();
                    drawing.queue_draw();
                } catch (Error e) { controls_label.set_text(e.message); break; }
            }
        }

        private string raw_values(Json.Object data) {
            var result = new StringBuilder();
            result.append(_("Pressed buttons")); result.append(": ");
            var buttons = data.get_object_member("buttons");
            bool any = false;
            foreach (unowned string name in buttons.get_members()) {
                if (!buttons.get_boolean_member(name)) continue;
                if (any) result.append(", ");
                result.append_printf("%d", int.parse(name) + 1);
                any = true;
            }
            if (!any) result.append("–");
            result.append("\n"); result.append(_("Axes")); result.append(": ");
            var axes = data.get_object_member("axes");
            bool first = true;
            foreach (unowned string name in axes.get_members()) {
                if (!first) result.append("  ");
                result.append_printf("%d: %.2f", int.parse(name) + 1, axes.get_int_member(name) / 32767.0);
                first = false;
            }
            return result.str;
        }

        private Json.Object? selected_object() {
            if (state == null || !state.has_member("devices") || !state.has_member("selected")) return null;
            var devices = state.get_array_member("devices");
            string node = state.get_string_member("selected");
            for (uint i = 0; i < devices.get_length(); i++) {
                var device = devices.get_object_element(i);
                if (device.get_string_member("node") == node) return device;
            }
            return null;
        }

        public string selected_transport() {
            var device = selected_object();
            return device != null ? device.get_string_member("transport") : "";
        }

        public bool selected_rumble() {
            var device = selected_object();
            return device != null && device.has_member("rumble") && device.get_boolean_member("rumble");
        }

        /* Battery percentage, or -1 when the controller does not report one. */
        public int selected_battery() {
            var device = selected_object();
            if (device == null || !device.has_member("battery") || device.get_null_member("battery")) return -1;
            return (int)device.get_int_member("battery");
        }

        /* Runs a controller action helper; returns an error message or null on success. */
        public async string? run_action(string action) {
            var device = selected_object();
            if (device == null) return _("No controller connected");
            string? stream_path = Environment.get_variable("WINDOESNOT_CONTROLLER_STREAM");
            if (stream_path == null || stream_path == "") stream_path = "/usr/lib/windoesnot/controller/controller_stream.py";
            string script = Path.build_filename(Path.get_dirname(stream_path), "controller_actions.py");
            try {
                var proc = new Subprocess.newv({"/usr/bin/python3", "-I", script, action, device.get_string_member("node")}, SubprocessFlags.NONE);
                yield proc.wait_async();
                switch (proc.get_exit_status()) {
                    case 0: return null;
                    case 3: return _("Not supported by this controller");
                    default: return _("The action failed");
                }
            } catch (Error e) { return e.message; }
        }

        public string describe_selected() {
            if (state == null || !state.has_member("buttons") || !state.has_member("axes")) return _("Unknown");
            return _("%u buttons, %u axes").printf(state.get_object_member("buttons").get_size(), state.get_object_member("axes").get_size());
        }

        public void select_device(string node) {
            if (process == null) return;
            try { process.get_stdin_pipe().write_all((node + "\n").data, null); }
            catch (Error e) { warning("Controller selection: %s", e.message); }
        }

        private int value(string group, string mapping, int code) {
            if (state == null || !state.has_member(group) || !state.has_member(mapping)) return 0;
            var map = state.get_object_member(mapping);
            string key = code.to_string();
            if (!map.has_member(key)) return 0;
            string index = map.get_int_member(key).to_string();
            var values = state.get_object_member(group);
            if (!values.has_member(index)) return 0;
            if (group == "buttons") return values.get_boolean_member(index) ? 1 : 0;
            return (int)values.get_int_member(index);
        }

        public void select_node(string node) {
            for (uint i = 0; i < device_nodes.length; i++)
                if (device_nodes[i] == node) { device_select.selected = i; return; }
        }

        private void update_render_model() {
            input_model.lx = (int16)value("axes", "axis_map", 0);
            input_model.ly = (int16)value("axes", "axis_map", 1);
            input_model.rx = (int16)value("axes", "axis_map", 3);
            input_model.ry = (int16)value("axes", "axis_map", 4);
            bool has_lt = state != null && state.get_object_member("axis_map").has_member("2");
            bool has_rt = state != null && state.get_object_member("axis_map").has_member("5");
            input_model.lt = has_lt ? (int16)((value("axes", "axis_map", 2) + 32767) / 2) : 0;
            input_model.rt = has_rt ? (int16)((value("axes", "axis_map", 5) + 32767) / 2) : 0;
            input_model.l2 = has_lt && input_model.lt > 2048;
            input_model.r2 = has_rt && input_model.rt > 2048;
            input_model.cross = value("buttons", "button_map", 0x130) != 0;
            input_model.circle = value("buttons", "button_map", 0x131) != 0;
            input_model.square = value("buttons", "button_map", 0x133) != 0;
            input_model.triangle = value("buttons", "button_map", 0x134) != 0;
            input_model.l1 = value("buttons", "button_map", 0x136) != 0;
            input_model.r1 = value("buttons", "button_map", 0x137) != 0;
            input_model.share = value("buttons", "button_map", 0x13a) != 0;
            input_model.options = value("buttons", "button_map", 0x13b) != 0;
            input_model.ps = value("buttons", "button_map", 0x13c) != 0;
            input_model.l3 = value("buttons", "button_map", 0x13d) != 0;
            input_model.r3 = value("buttons", "button_map", 0x13e) != 0;
            input_model.dpad_up = value("axes", "axis_map", 0x11) < 0 || value("buttons", "button_map", 0x220) != 0;
            input_model.dpad_down = value("axes", "axis_map", 0x11) > 0 || value("buttons", "button_map", 0x221) != 0;
            input_model.dpad_left = value("axes", "axis_map", 0x10) < 0 || value("buttons", "button_map", 0x222) != 0;
            input_model.dpad_right = value("axes", "axis_map", 0x10) > 0 || value("buttons", "button_map", 0x223) != 0;
        }

        public void stop() {
            stream = null;
            if (process != null) process.force_exit();
            process = null;
        }
    }
}

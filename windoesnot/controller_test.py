#!/usr/bin/env python3
"""WinDoesNot live controller test; never grabs or changes the input device."""
import errno
import os
from pathlib import Path
import sys
import gi
gi.require_version('Gtk', '4.0')
gi.require_version('Adw', '1')
from gi.repository import Adw, Gdk, Gio, GLib, Gtk
sys.path.insert(0, str(Path(__file__).resolve().parent))
from controller_inventory import list_controllers
from joystick_events import apply_events, read_control_maps


class ControllerDrawing(Gtk.DrawingArea):
    """Generic gamepad drawing; numbered controls remain available below it."""
    def __init__(self, app):
        super().__init__(height_request=200, hexpand=True)
        self.app = app
        self.set_draw_func(self.draw_controller)

    def draw_controller(self, _area, cr, width, height):
        cr.save()
        cr.translate(width / 2, height / 2)
        scale = min(width / 400.0, height / 230.0)
        cr.scale(scale, scale)
        cr.set_source_rgb(0.33, 0.34, 0.37)
        cr.move_to(-160, -54)
        cr.curve_to(-190, -45, -207, 63, -170, 83)
        cr.curve_to(-145, 96, -120, 42, -98, 40)
        cr.line_to(98, 40)
        cr.curve_to(120, 42, 145, 96, 170, 83)
        cr.curve_to(207, 63, 190, -45, 160, -54)
        cr.curve_to(120, -82, -120, -82, -160, -54)
        cr.close_path()
        cr.fill()
        # These positions are illustrative; the numbered event view below
        # remains the authoritative representation for unknown mappings.
        for center_x, axes in ((-65, (0x00, 0x01)), (62, (0x03, 0x04))):
            cr.set_source_rgb(0.13, 0.14, 0.16)
            cr.arc(center_x, 7, 28, 0, 6.2832)
            cr.fill()
            dx = max(-1, min(1, self.app.axes.get(self.app.axis_map.get(axes[0], -1), 0) / 32767.0)) * 9
            dy = max(-1, min(1, self.app.axes.get(self.app.axis_map.get(axes[1], -1), 0) / 32767.0)) * 9
            cr.set_source_rgb(0.48, 0.49, 0.52)
            cr.arc(center_x + dx, 7 + dy, 18, 0, 6.2832)
            cr.fill()
        cr.set_source_rgb(0.16, 0.17, 0.19)
        cr.rectangle(-145, -25, 43, 13)
        cr.rectangle(-130, -40, 13, 43)
        cr.fill()
        hat_x = self.app.axes.get(self.app.axis_map.get(0x10, -1), 0)
        hat_y = self.app.axes.get(self.app.axis_map.get(0x11, -1), 0)
        for code, active, x, y in ((0x220, hat_y < 0, -124, -34),
                                   (0x221, hat_y > 0, -124, -3),
                                   (0x222, hat_x < 0, -139, -18),
                                   (0x223, hat_x > 0, -108, -18)):
            if active or self.app.buttons.get(self.app.button_map.get(code, -1), False):
                cr.set_source_rgb(*self.app.accent_rgb)
                cr.arc(x, y, 4, 0, 6.2832)
                cr.fill()
        for code, x, y in ((0x130, 127, -8), (0x131, 145, -26), (0x134, 109, -26), (0x133, 127, -44)):
            if self.app.buttons.get(self.app.button_map.get(code, -1), False):
                cr.set_source_rgb(*self.app.accent_rgb)
            else:
                cr.set_source_rgb(0.16, 0.17, 0.19)
            cr.arc(x, y, 9, 0, 6.2832)
            cr.fill()
        cr.restore()


class ControllerTest(Adw.Application):
    def __init__(self):
        super().__init__(application_id='me.windoesnot.Controller.Test')
        self.fd = None
        self.node = None
        self.devices = []
        self.buttons = {}
        self.axes = {}
        self.axis_map = {}
        self.button_map = {}
        self.pending = b''
        self.button_widgets = {}
        self.axis_widgets = {}
        self.refresh_count = 0
        self.style_provider = None
        self.style_monitor = None
        self.accent_rgb = (0.996, 0.435, 0.176)
        self.language = 'de' if os.environ.get('LANG', '').lower().startswith('de') else 'en'

    def tr(self, de, en):
        return de if self.language == 'de' else en

    def refresh_style(self, *_args):
        config = os.path.join(GLib.get_user_config_dir(), 'quickshell/default/settings.txt')
        accent, radius, dark = '#fe6f2d', 10, True
        try:
            with open(config, encoding='utf-8') as settings:
                for line in settings:
                    key, separator, value = line.strip().partition('=')
                    if not separator:
                        continue
                    if key == 'darkMode':
                        dark = value != 'false'
                    elif key == 'uiLanguage':
                        self.language = 'de' if value.lower().startswith('de') else 'en'
                    elif key == 'accentColor' and len(value) == 7 and value[0] == '#':
                        try:
                            int(value[1:], 16)
                            accent = value
                        except ValueError:
                            pass
                    elif key == 'borderRadius':
                        try:
                            radius = max(0, min(40, int(value)))
                        except ValueError:
                            pass
        except OSError:
            pass
        Adw.StyleManager.get_default().set_color_scheme(
            Adw.ColorScheme.FORCE_DARK if dark else Adw.ColorScheme.FORCE_LIGHT)
        display = Gdk.Display.get_default()
        if self.style_provider is not None:
            Gtk.StyleContext.remove_provider_for_display(display, self.style_provider)
        self.style_provider = Gtk.CssProvider()
        rgb = tuple(int(accent[i:i + 2], 16) / 255 for i in (1, 3, 5))
        self.accent_rgb = rgb
        channels = [v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in rgb]
        luminance = 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2]
        foreground = '#17120e' if luminance > 0.45 else '#ffffff'
        self.style_provider.load_from_data(
            ('@define-color accent_bg_color %s; @define-color accent_color %s; '
             'button, entry { border-radius: %dpx; } '
             '.controller-pressed { background: %s; color: %s; }' %
             (accent, accent, radius, accent, foreground)).encode())
        Gtk.StyleContext.add_provider_for_display(display, self.style_provider,
                                                   Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION + 1)
        if hasattr(self, 'buttons_title'):
            self.buttons_title.set_text(self.tr('Tasten', 'Buttons'))
            self.axes_title.set_text(self.tr('Achsen', 'Axes'))
            self.mapping_note.set_text(self.tr('Allgemeine Darstellung · Tastenbelegung kann abweichen',
                                               'Generic illustration · button layout may differ'))
            self.controller_drawing.queue_draw()
            if self.node is None:
                self.status.set_text(self.tr('Kein Controller verbunden.', 'No controller connected.'))
            elif self.fd is not None:
                self.status.set_text(self.tr('Tasten drücken oder Sticks bewegen, um die Eingaben zu testen.',
                                             'Press buttons or move sticks to test input.'))

    def do_activate(self):
        self.refresh_style()
        try:
            directory = Gio.File.new_for_path(os.path.join(GLib.get_user_config_dir(), 'quickshell/default'))
            self.style_monitor = directory.monitor_directory(Gio.FileMonitorFlags.NONE, None)
            self.style_monitor.connect('changed', lambda _monitor, file, other, _event:
                                       self.refresh_style() if file.get_basename() == 'settings.txt' or
                                       (other is not None and other.get_basename() == 'settings.txt') else None)
        except GLib.Error:
            pass
        self.window = Adw.ApplicationWindow(application=self, title=self.tr('Controller-Test', 'Controller test'))
        self.window.set_default_size(500, 480)
        outer = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        outer.append(Adw.HeaderBar())
        body = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        for setter in (body.set_margin_top, body.set_margin_bottom, body.set_margin_start, body.set_margin_end):
            setter(20)
        self.selector = Gtk.DropDown()
        self.selector.connect('notify::selected', self.select_device)
        body.append(self.selector)
        self.status = Gtk.Label(xalign=0, wrap=True)
        self.status.set_text(self.tr('Kein Controller verbunden.', 'No controller connected.'))
        body.append(self.status)
        scroll = Gtk.ScrolledWindow(vexpand=True)
        content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        self.controller_drawing = ControllerDrawing(self)
        content.append(self.controller_drawing)
        self.mapping_note = Gtk.Label(label=self.tr('Allgemeine Darstellung · Tastenbelegung kann abweichen',
                                                   'Generic illustration · button layout may differ'),
                                      xalign=0, wrap=True)
        self.mapping_note.add_css_class('dim-label')
        content.append(self.mapping_note)
        self.buttons_title = Gtk.Label(label=self.tr('Tasten', 'Buttons'), xalign=0)
        self.buttons_title.add_css_class('heading')
        content.append(self.buttons_title)
        self.button_box = Gtk.FlowBox(selection_mode=Gtk.SelectionMode.NONE,
                                      max_children_per_line=8, column_spacing=6, row_spacing=6)
        content.append(self.button_box)
        self.axes_title = Gtk.Label(label=self.tr('Achsen', 'Axes'), xalign=0)
        self.axes_title.add_css_class('heading')
        content.append(self.axes_title)
        self.axis_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        content.append(self.axis_box)
        scroll.set_child(content)
        body.append(scroll)
        body.set_vexpand(True)
        outer.append(body)
        self.window.set_content(outer)
        self.window.connect('close-request', self.close_device)
        self.window.present()
        self.refresh_devices()
        GLib.timeout_add(50, self.tick)

    def close_device(self, *_args):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None
        return False

    def refresh_devices(self):
        new = list_controllers()
        if new == self.devices:
            return
        previous = self.node
        self.devices = new
        self.selector.set_model(Gtk.StringList.new([d['name'] for d in new]))
        index = next((i for i, d in enumerate(new) if d['node'] == previous), 0)
        self.selector.set_selected(index if new else Gtk.INVALID_LIST_POSITION)
        self.select_device()

    def select_device(self, *_args):
        selected = self.selector.get_selected()
        if selected >= len(self.devices):
            self.close_device()
            self.node = None
            self.status.set_text(self.tr('Kein Controller verbunden.', 'No controller connected.'))
            self.clear_inputs()
            return
        device = self.devices[selected]
        if self.fd is not None and self.node == device['node']:
            return
        self.close_device()
        self.node = device['node']
        self.buttons.clear()
        self.axes.clear()
        self.axis_map.clear()
        self.button_map.clear()
        self.clear_inputs()
        self.pending = b''
        try:
            self.fd = os.open(self.node, os.O_RDONLY | os.O_NONBLOCK | os.O_CLOEXEC)
            self.axis_map, self.button_map = read_control_maps(self.fd)
            self.status.set_text(self.tr('Tasten drücken oder Sticks bewegen, um die Eingaben zu testen.',
                                         'Press buttons or move sticks to test input.'))
        except OSError as error:
            self.status.set_text(self.tr('Controller erkannt, Zugriff nicht möglich: ',
                                         'Controller detected, but cannot be opened: ') + error.strerror)
            self.fd = None

    def tick(self):
        self.refresh_count += 1
        if self.refresh_count >= 40:
            self.refresh_count = 0
            self.refresh_devices()
        if self.fd is not None:
            try:
                while True:
                    data = os.read(self.fd, 1024)
                    if not data:
                        self.close_device()
                        break
                    self.pending = apply_events(self.pending + data, self.buttons, self.axes)
            except OSError as error:
                if error.errno not in (errno.EAGAIN, errno.EWOULDBLOCK):
                    self.close_device()
                    self.status.set_text(self.tr('Controller nicht mehr verfügbar.', 'Controller disconnected.'))
            self.update_inputs()
        return True

    def clear_inputs(self):
        self.button_widgets.clear()
        self.axis_widgets.clear()
        for box in (self.button_box, self.axis_box):
            while box.get_first_child() is not None:
                box.remove(box.get_first_child())

    def update_inputs(self):
        self.controller_drawing.queue_draw()
        for number, pressed in sorted(self.buttons.items()):
            if number not in self.button_widgets:
                label = Gtk.Label(label=str(number + 1))
                label.set_size_request(32, 32)
                label.add_css_class('card')
                self.button_box.append(label)
                self.button_widgets[number] = label
            label = self.button_widgets[number]
            if pressed:
                label.add_css_class('controller-pressed')
            else:
                label.remove_css_class('controller-pressed')
        for number, value in sorted(self.axes.items()):
            if number not in self.axis_widgets:
                bar = Gtk.ProgressBar(show_text=True, hexpand=True)
                self.axis_box.append(bar)
                self.axis_widgets[number] = bar
            value = max(-1.0, min(1.0, value / 32767.0))
            bar = self.axis_widgets[number]
            bar.set_fraction((value + 1.0) / 2.0)
            bar.set_text('%d: %+.2f' % (number + 1, value))


if __name__ == '__main__':
    raise SystemExit(ControllerTest().run(None))

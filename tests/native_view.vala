bool has_label(Gtk.Widget widget, string text) {
    if (widget is Gtk.Label && ((Gtk.Label)widget).label.contains(text)) return true;
    for (var child = widget.get_first_child(); child != null; child = child.get_next_sibling())
        if (has_label(child, text)) return true;
    return false;
}

int main(string[] args) {
    var app = new Adw.Application("me.windoesnot.Controller.NativeTest", ApplicationFlags.NON_UNIQUE);
    bool passed = false;
    app.activate.connect(() => {
        var window = new Adw.ApplicationWindow(app);
        var view = new Dstx.Widgets.GenericControllerView();
        window.content = view;
        window.set_default_size(700, 500);
        window.present();
        Timeout.add(1200, () => {
            passed = has_label(view, "Fixture Controller") && has_label(view, "1: 0.50");
            view.stop();
            window.destroy();
            app.quit();
            return Source.REMOVE;
        });
    });
    app.run(args);
    if (!passed) { stderr.printf("FAIL: native view did not render controller data\n"); return 1; }
    stdout.printf("PASS: native controller view receives and renders input\n");
    return 0;
}

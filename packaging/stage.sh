#!/bin/bash
# Stage compiled artifacts into a package root; never installs to the host.
set -euo pipefail
root=${1:?pass an absolute package staging directory}
build=${2:?pass the Meson build directory}
[ "${WDN_PACKAGE_BUILD:-}" = 1 ] || case "$root" in /tmp/*) ;; *) echo "Only /tmp staging is supported" >&2; exit 2;; esac
src=$(cd "$(dirname "$0")/.." && pwd)
DESTDIR="$root" meson install -C "$build" --no-rebuild
install -Dm755 "$build/dstx-gui" "$root/usr/bin/windoesnot-controller"
install -Dm755 "$src/dstx/dstx" "$root/usr/bin/dstx"
install -Dm755 "$src/dstx/dstx-dbus" "$root/usr/bin/dstx-dbus"
install -Dm755 "$src/packaging/windoesnot-controller-test" "$root/usr/bin/windoesnot-controller-test"
for module in controller_test.py controller_inventory.py controller_stream.py controller_actions.py joystick_events.py; do
    install -Dm644 "$src/windoesnot/$module" "$root/usr/lib/windoesnot/controller/$module"
done
install -Dm644 "$src/packaging/me.windoesnot.Controller.png" "$root/usr/share/icons/hicolor/128x128/apps/me.windoesnot.Controller.png"
install -Dm644 "$src/packaging/dstx.sysusers" "$root/usr/lib/sysusers.d/windoesnot-controller.conf"
install -Dm644 "$src/packaging/dstx-daemon.service" "$root/usr/lib/systemd/system/dstx-daemon.service"
install -Dm644 "$src/packaging/dstx-dbus.service" "$root/usr/lib/systemd/system/dstx-dbus.service"
install -Dm644 "$src/packaging/windoesnot-controller.preset" "$root/usr/lib/systemd/system-preset/90-windoesnot-controller.preset"
install -Dm644 "$src/packaging/windoesnot-controller-enable.hook" "$root/usr/share/libalpm/hooks/windoesnot-controller-enable.hook"
install -Dm644 "$src/dstx/data/org.dstx.Bridge.conf" "$root/usr/share/dbus-1/system.d/org.dstx.Bridge.conf"
install -Dm644 "$src/dstx/data/99-dstx.rules" "$root/usr/lib/udev/rules.d/99-dstx.rules"
install -Dm644 "$src/dstx/data/61-dstx-private.rules" "$root/usr/lib/udev/rules.d/61-dstx-private.rules"
install -Dm644 "$src/LICENSE" "$root/usr/share/licenses/windoesnot-controller/LICENSE"

# WinDoesNot Controller: DSTX fork (daemon, D-Bus bridge, GTK4/libadwaita app) for gamepads.
# Built inside the image from the pinned commit (tools/prepare-profile.py stages the archive and its hash).
pkgname=windoesnot-controller
pkgver=0.7.1
pkgrel=1
pkgdesc='Use any gamepad as an Xbox controller on the WinDoesNot desktop (fork of DSTX)'
arch=(x86_64)
url='https://github.com/Bennch/windoesnot-controller'
license=('GPL3')
depends=('cjson' 'dbus' 'glib2' 'gtk4' 'libadwaita' 'libgee' 'json-glib' 'librsvg' 'python' 'python-gobject' 'systemd')
makedepends=('gcc' 'make' 'meson' 'vala' 'gettext' 'pkgconf')
source=()
sha256sums=()

build() {
  cd "$pkgname-$pkgver"
  # The Makefile has no header dependencies and ignores makepkg's CFLAGS (plain -O2, no -march): always from scratch
  make -C dstx clean-dynamic
  make -C dstx dynamic-core dynamic-bridge
  arch-meson dstx-gui build
  meson compile -C build
}

package() {
  cd "$pkgname-$pkgver"
  WDN_PACKAGE_BUILD=1 bash packaging/stage.sh "$pkgdir" build
  install -Dm644 packaging/windoesnot-controller.modules "$pkgdir/usr/lib/modules-load.d/windoesnot-controller.conf"
}

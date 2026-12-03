#!/bin/bash
# Install/remove the staged WinDoesNot Controller on THIS host. Needs root.
#   sudo packaging/host-install.sh install [/tmp/wdn-stage]
#   sudo packaging/host-install.sh uninstall
set -euo pipefail
action=${1:?usage: host-install.sh install|uninstall [stage-dir]}
stage=${2:-/tmp/wdn-stage}
state=/var/lib/windoesnot-controller
manifest=$state/manifest
[ "$(id -u)" = 0 ] || { echo 'run as root (sudo)' >&2; exit 1; }
user=${SUDO_USER:-}
units=(dstx-dbus.service dstx-daemon.service)

refresh() {
    systemd-sysusers /usr/lib/sysusers.d/windoesnot-controller.conf 2>/dev/null || true
    systemctl daemon-reload
    udevadm control --reload && udevadm trigger --subsystem-match=input --subsystem-match=hidraw || true
    systemctl reload dbus 2>/dev/null || systemctl reload dbus-broker 2>/dev/null || true
    update-desktop-database /usr/share/applications 2>/dev/null || true
    gtk-update-icon-cache -q /usr/share/icons/hicolor 2>/dev/null || true
}

case $action in
install)
    [ -x "$stage/usr/bin/windoesnot-controller" ] || { echo "no staged build in $stage" >&2; exit 1; }
    pacman -Q cjson >/dev/null 2>&1 || pacman -S --needed --noconfirm cjson
    mkdir -p "$state"
    ( cd "$stage" && find . -type f | sed 's|^\.||' | sort ) > "$manifest"
    # file by file as root:root; never copy directory metadata onto /usr
    while read -r f; do
        mode=$(stat -c %a "$stage$f")
        install -D -m "$mode" -o root -g root "$stage$f" "$f"
    done < "$manifest"
    refresh
    [ -n "$user" ] && getent group dstx >/dev/null && usermod -aG dstx "$user"
    systemctl enable --now "${units[@]}"
    echo "Installed. Log out/in (or 'newgrp dstx') so $user picks up the dstx group."
    ;;
uninstall)
    systemctl disable --now "${units[@]}" 2>/dev/null || true
    [ -f "$manifest" ] && while read -r f; do rm -f -- "$f"; done < "$manifest"
    rmdir /usr/lib/windoesnot/controller /usr/share/dstx-gui /usr/share/licenses/windoesnot-controller 2>/dev/null || true
    rm -rf "$state"
    refresh
    echo "Removed (group 'dstx' and package 'cjson' left in place)."
    ;;
*) echo "unknown action $action" >&2; exit 2;;
esac

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
# One-command DKMS + udev installer for aries-open-driver (aries_open.ko).
set -euo pipefail

HERE=$(cd -- "$(dirname -- "$0")" && pwd)
PKG=$(awk -F= '/^PACKAGE_NAME=/{gsub(/"/, "", $2); print $2}' "$HERE/dkms.conf")
VER=$(awk -F= '/^PACKAGE_VERSION=/{gsub(/"/, "", $2); print $2}' "$HERE/dkms.conf")
SRC="/usr/src/${PKG}-${VER}"
UDEV_RULE="/etc/udev/rules.d/60-aries-open.rules"
KERNEL="${KERNEL:-$(uname -r)}"
ACTION="install"
LOAD_MODULE=1

usage() {
    cat <<EOF
Usage: $(basename "$0") [--status | --uninstall] [--no-load] [--kernel RELEASE]

Options:
  --status          Print DKMS, kernel module, device node, and hwmon status (no root needed)
  --uninstall       Unload aries_open and remove DKMS registration and udev rule (requires root)
  --no-load         Install DKMS module and udev rule without running modprobe
  --kernel RELEASE  Target kernel release (default: uname -r)
  -h, --help        Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --status) ACTION="status"; shift ;;
        --uninstall) ACTION="uninstall"; shift ;;
        --no-load) LOAD_MODULE=0; shift ;;
        --kernel) KERNEL="${2:?Missing kernel release}"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

show_status() {
    echo "kernel: $KERNEL"
    if command -v dkms >/dev/null 2>&1; then
        # dkms status -m exits 0 with no output when the module is not registered.
        local entry
        entry=$(dkms status -m "$PKG" 2>/dev/null || true)
        if [[ -n $entry ]]; then
            printf '%s\n' "$entry"
        else
            echo "dkms: $PKG not installed"
        fi
    else
        echo "dkms: not found"
    fi
    if [[ -d /sys/module/aries_open ]]; then
        echo "module: aries_open loaded ($(cat /sys/module/aries_open/srcversion 2>/dev/null || echo unknown))"
    else
        echo "module: aries_open not loaded"
    fi
    ls -l /dev/aries* 2>/dev/null || echo "devices: none (/dev/aries* absent)"
    if [[ -d /sys/class/hwmon ]]; then
        grep -l '^aries' /sys/class/hwmon/hwmon*/name 2>/dev/null || true
    fi
}

check_idle_devices() {
    if command -v fuser >/dev/null 2>&1; then
        local dev
        for dev in /dev/aries*; do
            if [[ -e $dev ]] && fuser "$dev" >/dev/null 2>&1; then
                echo "Active client holds $dev. Stop ARIES clients first." >&2
                exit 1
            fi
        done
    fi
}

if [[ $ACTION == "status" ]]; then
    show_status
    exit 0
fi

test "$EUID" -eq 0 || { echo "Run as root (sudo $0 ...)." >&2; exit 1; }

if [[ $ACTION == "uninstall" ]]; then
    check_idle_devices
    if [[ -d /sys/module/aries_open ]]; then
        rmmod aries_open
    fi
    if command -v dkms >/dev/null 2>&1; then
        dkms remove -m "$PKG" -v "$VER" --all 2>/dev/null || true
    fi
    rm -rf "$SRC" "$UDEV_RULE"
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules || true
    fi
    echo "Removed $PKG/$VER."
    exit 0
fi

for cmd in dkms make depmod modprobe rmmod; do
    command -v "$cmd" >/dev/null 2>&1 || { echo "Missing required command: $cmd" >&2; exit 1; }
done
test -d "/lib/modules/$KERNEL/build" || {
    echo "Missing kernel headers: /lib/modules/$KERNEL/build" >&2
    exit 1
}

check_idle_devices

if [[ -d /sys/module/aries_open ]]; then
    rmmod aries_open
fi
dkms remove -m "$PKG" -v "$VER" --all 2>/dev/null || true
rm -rf "$SRC"
mkdir -p "$SRC"
cp -R "$HERE"/. "$SRC"/
rm -rf "$SRC/.git"
chown -R root:root "$SRC"

dkms add -m "$PKG" -v "$VER"
dkms build -m "$PKG" -v "$VER" -k "$KERNEL"
dkms install -m "$PKG" -v "$VER" -k "$KERNEL"
depmod -a "$KERNEL"

install -m 0644 "$HERE/60-aries-open.rules" "$UDEV_RULE"
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
    udevadm trigger --subsystem-match=aries 2>/dev/null || true
fi

if [[ $LOAD_MODULE -eq 1 ]]; then
    modprobe aries_open
fi

show_status
echo "Add your user to the render group for non-root access: sudo usermod -aG render \$USER"

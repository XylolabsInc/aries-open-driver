#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
# Check the DKMS line of `install.sh --status` with stub dkms commands on PATH (no root, no card).
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")/.." && pwd)
stub=$(mktemp -d "${TMPDIR:-/tmp}/aries-open-test.XXXXXXXX")
trap 'rm -rf "$stub"' EXIT

check() {
    local name=$1 path=$2 want=$3 got
    got=$(PATH="$path" BASH_ENV='' "$BASH" "$here/install.sh" --status | sed -n 2p)
    if [[ $got != "$want" ]]; then
        echo "FAIL $name: got '$got', want '$want'" >&2
        exit 1
    fi
    echo "ok $name"
}

mkdir "$stub/empty" "$stub/installed" "$stub/none"
# `dkms status -m` prints nothing and exits 0 for a module that is not registered.
printf '#!/bin/sh\nexit 0\n' > "$stub/empty/dkms"
printf '#!/bin/sh\necho "aries-open-driver/1.15.0, 6.8.0-149-generic, x86_64: installed"\n' > "$stub/installed/dkms"
chmod +x "$stub/empty/dkms" "$stub/installed/dkms"
for cmd in dirname awk uname ls grep; do
    ln -s "$(command -v "$cmd")" "$stub/none/$cmd"
done

check not-installed "$stub/empty:$PATH" "dkms: aries-open-driver not installed"
check installed "$stub/installed:$PATH" "aries-open-driver/1.15.0, 6.8.0-149-generic, x86_64: installed"
check no-dkms "$stub/none" "dkms: not found"

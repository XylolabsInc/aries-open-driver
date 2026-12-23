<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# Set up aries-open-driver with a coding agent

```sh
claude "Set up https://github.com/XylolabsInc/aries-open-driver by following its docs/agent-quickstart.md"
```

Start it in an empty folder. Codex and other coding agents take the same text.

## For the agent

- Ask the user before you use sudo, install or load a driver, or open a card.
- Read [README.md](../README.md) and [AGENTS.md](../AGENTS.md) first. The steps below clone the repository themselves; git may warn that the release tag "is not a commit", which is harmless.
- Run the prerequisite checks. If something is missing, tell the user and ask before you install it. If not, carry on without asking. Skip everything marked "needs the device" unless the user wants to use a card.
- Follow [Steps](#steps) with the release they name, as far as the smoke test. Build the module for the running kernel without loading it. That needs the kernel headers, but no root and no card. Without headers, run the installer check under the smoke test instead; it prints a usage line, not the version below. Stop there; the rest of the page is for later requests. The last output line should be:

  ```text
  1.15.0-open2
  ```

- Show the user the real output, say whether it matches, and list what you installed and where.

## What to ask for next

- "Install the driver with DKMS and show me the output of ./install.sh --status."
- "My MLA100 does not appear as /dev/aries0. Find out why and list the fixes before you change anything."

Installing or removing the module needs root, and loading it touches the card.

## Steps

Prerequisites; the comment after each command is the expected result. The
build needs no card; `install.sh` needs root.

```sh
git --version                                               # any git
uname -sr                                                   # Linux 5.15 to 7.0
test -d "/lib/modules/$(uname -r)/build" && echo headers-ok # headers-ok
dkms --version                                              # dkms-<version>
make --version | head -n 1                                  # GNU Make <version>
gcc --version | head -n 1                                   # same major version as in /proc/version
command -v depmod modprobe rmmod fuser udevadm | wc -l      # 5 (from kmod, psmisc and udev)
df -Pk /var/lib | awk 'NR==2 {print ($4 >= 102400) ? "disk-ok" : "need 100 MiB"}'  # disk-ok
lsmod | awk '$1 == "aries"' | wc -l                         # 0 (Mobilint's aries module not loaded)
mokutil --sb-state                                          # SecureBoot disabled, or set up MOK signing (below)
lspci -nn -d 209f:0000                                      # needs the device: one line per MLA100 card
```

Clone the `v0.1.2` release:

```sh
git clone --branch v0.1.2 --depth 1 https://github.com/XylolabsInc/aries-open-driver.git
cd aries-open-driver
```

Smoke test, without root or a card (needs the headers; set `KDIR=` to build
against another kernel):

```sh
make modules >/dev/null && modinfo -F version aries_open.ko && make clean >/dev/null
```

Expected output: `1.15.0-open2`. On a host without headers,
`bash -n install.sh && ./install.sh --help | head -n 1` checks the installer
and prints `Usage: install.sh [--status | --uninstall] [--no-load] [--kernel RELEASE]`.

Install it. This needs the device, root and the user's consent. The DKMS
package version is `1.15.0`, from `dkms.conf`:

```sh
sudo fuser /dev/aries* 2>/dev/null   # no PIDs: no program holds a card
sudo ./install.sh                    # DKMS build and install, udev rule, modprobe aries_open
sudo usermod -aG render "$USER"      # non-root access to /dev/aries*; log in again
```

Then check it, which also needs the device:

```sh
./install.sh --status                                  # DKMS state, srcversion, /dev/aries* nodes, hwmon
cat /sys/module/aries_open/version                     # 1.15.0-open2
ls -l /dev/aries0                                      # crw-rw---- ... root render ...
sudo dmesg | grep -E "aries_open|aries0" | tail -n 15  # ends with "aries0 ready (MSI vectors=..."
```

With [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime)
installed, `aries-rt info` reads the card's identity and telemetry and
`aries-rt selftest` runs DMA, scheduler and parser checks on it.

Common failures:

- `Run as root (sudo ./install.sh ...).` → rerun with `sudo`; only `--status` and `--help` run as a normal user.
- `Missing required command: dkms` (or `make`, `depmod`, `modprobe`, `rmmod`) → install that package and rerun.
- `Missing kernel headers: /lib/modules/<release>/build` from `install.sh`, or `make[1]: *** /lib/modules/<release>/build: No such file or directory.  Stop.` from `make modules` → install the headers for that release (`linux-headers-$(uname -r)` on Debian and Ubuntu).
- `Active client holds /dev/aries0. Stop ARIES clients first.` → `sudo fuser -v /dev/aries*` names the holders; stop them and rerun.
- `Key was rejected by service` from `modprobe` → set `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf`, enroll the key with `mokutil --import`, rerun.
- `devices: none (/dev/aries* absent)` from `--status` while `lspci` lists the card → Mobilint's `aries` module has it: `sudo modprobe -r aries`, then `sudo ./install.sh`.

Outputs:

- `aries_open.ko` and object files in the checkout after `make modules` (`make clean` removes them).
- `/usr/src/aries-open-driver-1.15.0/`: the source copy DKMS builds from.
- `/var/lib/dkms/aries-open-driver/1.15.0/`: the DKMS build tree, with the build log in `build/make.log`.
- `/lib/modules/<release>/updates/dkms/aries_open.ko*`: the installed module.
- `/etc/udev/rules.d/60-aries-open.rules`, the `/dev/aries<N>` nodes (mode `0660`, group `render`) and an `aries*` entry under `/sys/class/hwmon/`.
- Probe, reset and DMA messages in `dmesg`.

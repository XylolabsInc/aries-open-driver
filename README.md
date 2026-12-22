<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/xylolabs-lockup-dark.svg">
    <img src="assets/xylolabs-lockup.svg" alt="Xylolabs" width="360">
  </picture>
</p>

<h1 align="center">aries-open-driver</h1>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--only-555555" alt="GPL-2.0-only license"></a>
  <img src="https://img.shields.io/badge/language-C-007ec6" alt="Language C">
  <a href="https://huggingface.co/collections/Xylolabs/mobilint-npu-6b21e5f45f42de7cebea5038"><img src="https://img.shields.io/badge/Hugging%20Face-collection-ffbf00" alt="Hugging Face collection"></a>
  <a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/README.md"><img src="https://img.shields.io/badge/docs-read-007ec6" alt="Documentation"></a>
</p>

`aries_open` is a Linux PCIe driver for the Mobilint ARIES NPU on the MLA100
card. It creates one `/dev/aries<N>` node per card, which
[aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) opens
to load and run models. It is derived from Mobilint's GPL `aries-driver` 1.15.

## How to start with agents

Start Claude Code, Codex, Antigravity or another coding agent in an empty folder and paste this:

```text
Set up https://github.com/XylolabsInc/aries-open-driver for me.
1. Read its README.md and AGENTS.md on GitHub first; the quickstart clones the repository itself.
2. Run the prerequisite checks and tell me what is missing before you install anything.
3. Follow "Quickstart (for agents)" in the README with the release it names: build the kernel module for my running kernel without loading it. Note: the module build needs kernel headers but no root and no card; if there are no headers, run the installer check the README gives instead.
4. Run the smoke test. It should end with:
   1.15.0-open2
5. Show me the real output, say whether it matches, and list what you installed and where.
Ask me before you use sudo, install or load a driver, or open a card.
```

Then ask for what you need, for example:

- "Install the driver with DKMS and show me the output of ./install.sh --status."
- "My MLA100 does not appear as /dev/aries0. Find out why and list the fixes before you change anything."

Installing or removing the module needs root, and loading it touches the card. The prompt makes the agent ask before it does either. While cloning a release, git may warn that the tag "is not a commit"; that is harmless. [AGENTS.md](AGENTS.md) has the rules for working on the code.

## Quickstart (for agents)

Prerequisites; the comment after each command is the expected result. The
build needs no card; `install.sh` needs root.

```sh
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

Install the `v0.1.2` release. Its DKMS package version is `1.15.0`, from
`dkms.conf`.

```sh
git clone --branch v0.1.2 --depth 1 https://github.com/XylolabsInc/aries-open-driver.git
cd aries-open-driver
sudo fuser /dev/aries* 2>/dev/null   # no PIDs: no program holds a card
sudo ./install.sh                    # DKMS build and install, udev rule, modprobe aries_open
sudo usermod -aG render "$USER"      # non-root access to /dev/aries*; log in again
```

Smoke test, without root or a card (needs the headers; set `KDIR=` to build
against another kernel):

```sh
make modules >/dev/null && modinfo -F version aries_open.ko && make clean >/dev/null
```

Expected output: `1.15.0-open2`. On a host without headers,
`bash -n install.sh && ./install.sh --help | head -n 1` checks the installer
and prints `Usage: install.sh [--status | --uninstall] [--no-load] [--kernel RELEASE]`.

Needs the device:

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

### Slow start (for humans)

`aries_open` is a kernel module, so it has to be built for the kernel you run.
DKMS builds it now and again after each kernel update.

1. Install your kernel's headers, `dkms`, `make` and a C compiler. The build needs them; it does not need the card.
2. Unload Mobilint's `aries` module if it is loaded (`sudo modprobe -r aries`). Only one driver can bind the card.
3. Run `sudo ./install.sh`. It registers the source with DKMS, builds and installs the module, adds the udev rule and loads `aries_open`.
4. Add yourself to the `render` group and log in again, so you can open `/dev/aries0` without root.
5. Check with `./install.sh --status`, then install aries-open-runtime and run `aries-rt info`.

[docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md) covers Secure Boot, IOMMU and
recovery; [AGENTS.md](AGENTS.md) maps the source files.

## Installer options

| Option | Effect |
| --- | --- |
| `--status` | Print status only (no root needed) |
| `--no-load` | Install the DKMS module and udev rule without loading the module |
| `--kernel RELEASE` | Build for another installed kernel (default: `uname -r`) |
| `--uninstall` | Unload `aries_open`, remove the DKMS module and the udev rule |

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Largest DMA transfer, in bytes, that polls for completion instead of waiting for an interrupt (`0` always uses interrupts) |
| `msi_vectors` | `32` | MSI/MSI-X vectors to request (`1` to `32`; falls back to one vector) |
| `max_dma_bytes` | `268435456` | Largest single DMA allocation or transfer in bytes (256 MiB; capped at 1 GiB) |

## Documentation

- [docs/device-interface.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/device-interface.md): ioctls, sysfs
  attributes, `hwmon` channels and udev.
- [docs/memory-map-and-dma.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/memory-map-and-dma.md): BAR windows, DDR
  banks and the DMA engine.
- [docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md): core hangs, PCI reset
  and error codes.
- [aries-open-suite](https://github.com/XylolabsInc/aries-open-suite): the
  driver, runtime and compiler together, with measured results.

## License

`GPL-2.0-only` ([LICENSE](LICENSE), [NOTICE](NOTICE)). Copyright (c) 2026
Jiyong Youn (hletrd), Xylolabs Inc. Derived from Mobilint `aries-driver 1.15`
(`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

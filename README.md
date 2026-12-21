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

## Requirements

- An MLA100 card (PCI ID `209f:0000`).
- Linux 5.15 to 7.0 with headers for the running kernel
  (`/lib/modules/$(uname -r)/build`).
- `dkms`, `make`, a C compiler, `kmod` and udev. Install `fuser` (psmisc)
  too, so the installer can check that no program is using the card.
- With Secure Boot on, set `mok_signing_key` and `mok_certificate` in
  `/etc/dkms/framework.conf` so DKMS signs the module.

Only one driver can bind the card. If Mobilint's `aries` module is loaded,
unload it first with `sudo modprobe -r aries`.

## Install

```sh
git clone https://github.com/XylolabsInc/aries-open-driver.git
cd aries-open-driver
sudo ./install.sh
```

The installer copies the tree to `/usr/src/aries-open-driver-1.15.0`, builds
and installs the module with DKMS for the running kernel, installs the udev
rule `/etc/udev/rules.d/60-aries-open.rules` and loads `aries_open`. With
`fuser` installed, it stops before touching the module if a program has a
`/dev/aries*` node open.

The udev rule gives the device nodes mode `0660` and group `render`. To use
the card without root, add yourself to that group and log in again:

```sh
sudo usermod -aG render "$USER"
```

## Check the card

```sh
./install.sh --status
ls -l /dev/aries0
```

`--status` needs no root. It prints the DKMS state, whether `aries_open` is
loaded and its srcversion, the `/dev/aries*` nodes and any ARIES `hwmon`
device. After installing aries-open-runtime, `aries-rt info` reads the card's
identity and telemetry, and `aries-rt selftest` runs DMA, scheduler and
parser checks on it.

## Installer options

| Option | Effect |
| --- | --- |
| `--status` | Print status only (no root needed) |
| `--no-load` | Install the DKMS module and udev rule without loading the module |
| `--kernel RELEASE` | Build for another installed kernel (default: `uname -r`) |
| `--uninstall` | Unload `aries_open`, remove the DKMS module and the udev rule |

To build the module in the source tree without installing it, run
`make modules` (set `KDIR=` for other kernel headers).

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Largest DMA transfer, in bytes, that polls for completion instead of waiting for an interrupt (`0` always uses interrupts) |
| `msi_vectors` | `32` | MSI/MSI-X vectors to request (`1` to `32`; falls back to one vector) |
| `max_dma_bytes` | `268435456` | Largest single DMA allocation or transfer in bytes (256 MiB; capped at 1 GiB) |

## Quickstart for agents

On a Linux host with the running kernel's headers, build the module and read
the status without root:

```sh
make modules && test -s aries_open.ko && ./install.sh --status
```

Exit 0 means the module built. `--status` exits 0 whether or not a card is
present; `test -c /dev/aries0` exits 0 only when the first device node exists.
The driver has no simulator, so anything past this needs the card.

Before `sudo -n ./install.sh` or `--uninstall`, check that
`sudo -n fuser /dev/aries*` prints no PIDs. The installer exits 1 when it is
not run as root, a tool or the kernel headers are missing, or a program holds
a device node, and exits 2 on an unknown option. See [AGENTS.md](AGENTS.md)
for the source layout.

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

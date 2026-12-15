<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.) -->

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/xylolabs-lockup-dark.svg">
    <img src="assets/xylolabs-lockup.svg" alt="Xylolabs" width="360">
  </picture>
</p>

<h1 align="center">aries-open-driver</h1>

<p align="center"><b>Open-source Linux PCIe kernel driver for Mobilint ARIES (MLA100) NPUs</b></p>

<p align="center">
  <img alt="Mobilint ARIES MLA100" src="https://img.shields.io/badge/Mobilint-ARIES%20MLA100-0B4F9C">
  <img alt="Linux 5.15 to 7.0" src="https://img.shields.io/badge/Linux-5.15--7.0-FCC624?logo=linux&amp;logoColor=black">
  <img alt="FAST_ABI v1" src="https://img.shields.io/badge/FAST__ABI-v1-41B9B9">
  <img alt="License: GPL-2.0-only" src="https://img.shields.io/badge/license-GPL--2.0--only-555555">
</p>

Linux PCIe kernel module (`aries_open.ko`) for Mobilint ARIES / MLA100 accelerators (`0x209F:0x0000` and `0x1556:0x1111`), built for Linux 5.15 through 7.0. Pairs with [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) and [aries-open-compiler](https://github.com/XylolabsInc/aries-open-compiler).

## Capabilities

- Compatible `/dev/aries<N>` ioctl ABI (`ARIES_IOC_*`) across 2 clusters x 5 cores (2 global cores and 8 local cores), NPU DDR allocation, PLDA scatter-gather DMA, and PMIC telemetry.
- `FAST_ABI v1` extensions: polled DMA fast path for transfers up to 64 KiB (`poll_dma_threshold` and `ARIES_OPEN_IOC_DMA_POLL`), batched command-queue submission (`ARIES_OPEN_IOC_SUBMIT_BATCH`), and capability discovery (`ARIES_OPEN_IOC_FAST_INFO`).
- Up to 32 MSI/MSI-X vectors with fallback to single-vector MSI or legacy INTx.
- Linux `hwmon` sensors (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`) alongside sysfs chip and core attributes.
- Per-file-descriptor NPU DDR and pinned DMA tracking so process exits and crashes release device memory cleanly.
- Surprise-removal and Thunderbolt hotplug guards (`pci_channel_offline` / `pci_device_is_present`) with PCIe error handlers.

## Build

```sh
make
```

To build against a specific kernel tree:

```sh
make KDIR=/lib/modules/<kernel-release>/build
```

## DKMS and udev install

The device node grants DMA and register access. Create the dedicated
`aries` group before loading the rule and grant membership only to trusted
accelerator clients. Existing `render` users need explicit membership and
a new login or service restart.

```sh
getent group aries >/dev/null || sudo groupadd --system aries
sudo cp -r . /usr/src/aries-open-driver-1.15.0
sudo dkms add -m aries-open-driver -v 1.15.0
sudo dkms build -m aries-open-driver -v 1.15.0
sudo dkms install -m aries-open-driver -v 1.15.0
sudo cp 60-aries-open.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=aries --action=change
```

On Secure Boot hosts, set `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf` before running `dkms build`.

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Max DMA transfer in bytes using the polled fast path (`0` forces IRQ mode) |
| `msi_vectors` | `32` | Requested MSI/MSI-X vectors (`1..32`, falls back to `1`) |

## License

`GPL-2.0-only`. See [LICENSE](LICENSE), [NOTICE](NOTICE), and [ORIGINS.md](ORIGINS.md).

Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.).

Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver), Copyright (c) 2019- Mobilint Inc., GPL kernel module.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

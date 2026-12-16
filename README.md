<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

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

Linux PCIe kernel module (`aries_open.ko`) for Mobilint ARIES / MLA100 (`0x209F:0x0000`) on Linux 5.15 through 7.0. Pairs with [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) and [aries-open-compiler](https://github.com/XylolabsInc/aries-open-compiler).

## Capabilities

- `/dev/aries<N>` ioctl ABI (`ARIES_IOC_*`) for 2 clusters x 5 cores (2 global, 8 local), on-card NPU DDR allocation, PLDA SG-DMA, and PMIC telemetry.
- `FAST_ABI v1`: polled DMA up to 64 KiB (`poll_dma_threshold`, `ARIES_OPEN_IOC_DMA_POLL`), batched CQ submission (`ARIES_OPEN_IOC_SUBMIT_BATCH`), and capability discovery (`ARIES_OPEN_IOC_FAST_INFO`).
- Up to 32 MSI/MSI-X vectors with fallback to single-vector MSI or legacy INTx.
- Linux `hwmon` sensors (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`) and sysfs chip/per-core attributes.
- Per-FD DDR and pinned DMA tracking, DMA quarantine, post-quarantine PCI function reset (`pci_reset_function_locked`), hotplug guards (`pci_channel_offline`, `pci_device_is_present`), BAR `mmap` revocation, and PCIe error handlers.

## Build

```sh
make
```

Against a specific kernel tree:

```sh
make KDIR=/lib/modules/<kernel-release>/build
```

## DKMS and udev install

```sh
sudo cp -r . /usr/src/aries-open-driver-1.15.0
sudo dkms add -m aries-open-driver -v 1.15.0
sudo dkms build -m aries-open-driver -v 1.15.0
sudo dkms install -m aries-open-driver -v 1.15.0
sudo cp 60-aries-open.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

On Secure Boot hosts, set `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf` before `dkms build`.

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Max polled DMA transfer in bytes (`0` forces IRQ mode) |
| `msi_vectors` | `32` | Requested MSI/MSI-X vectors (`1..32`, falls back to `1`) |
| `max_dma_bytes` | `268435456` | Max single DMA alloc/transfer in bytes (default 256 MiB, hard cap 1 GiB) |

## Documentation

- [docs/README.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/README.md): driver docs index and cross-links across the ARIES open stack.
- [docs/memory-map-and-dma.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/memory-map-and-dma.md): BAR0/BAR2/BAR4 map, 4 x 4 GiB DDR banks, PLDA SG-DMA, pin limits, IOMMU `DMA`, and quarantine/reset.
- [docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md): core hang diagnostics (`core_st`), PCI secondary-bus reset, and errno reference.

## License

`GPL-2.0-only`. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.

Derived from Mobilint `aries-driver 1.15` (`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

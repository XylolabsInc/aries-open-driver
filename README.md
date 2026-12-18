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

<p align="center"><a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/README.md">Docs</a> · <a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/memory-map-and-dma.md">Memory map &amp; DMA</a> · <a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/device-interface.md">Device interface</a> · <a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md">Troubleshooting</a> · <a href="https://github.com/XylolabsInc/aries-open-suite">Suite</a></p>

Linux PCIe kernel module (`aries_open.ko`) for Mobilint ARIES / MLA100 (`0x209F:0x0000`) on Linux 5.15 through 7.0. Pairs with [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime), [aries-open-compiler](https://github.com/XylolabsInc/aries-open-compiler), and [aries-open-suite](https://github.com/XylolabsInc/aries-open-suite).

## Capabilities

- `/dev/aries<N>` ioctl ABI (`ARIES_IOC_*`) for 2 clusters x 5 cores (2 global, 8 local), NPU DDR allocation, PLDA SG-DMA, and PMIC telemetry.
- `FAST_ABI v1`: polled DMA up to 64 KiB (`poll_dma_threshold`, `ARIES_OPEN_IOC_DMA_POLL`), batched CQ submission (`ARIES_OPEN_IOC_SUBMIT_BATCH`), and capability discovery (`ARIES_OPEN_IOC_FAST_INFO`).
- Up to 32 MSI/MSI-X vectors with fallback to single-vector MSI or legacy INTx, Linux `hwmon` (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`), and sysfs chip/core attributes.
- Per-FD DDR and pinned DMA tracking, DMA quarantine with post-quarantine PCI function reset (`pci_reset_function_locked`), hotplug guards (`pci_channel_offline`, `pci_device_is_present`), BAR `mmap` revocation, and PCIe error handlers.

## Build and DKMS install

```sh
make                                         # or: make KDIR=/lib/modules/<kernel-release>/build

# DKMS + udev install (set mok_signing_key / mok_certificate in /etc/dkms/framework.conf on Secure Boot)
sudo cp -r . /usr/src/aries-open-driver-1.15.0
sudo dkms add -m aries-open-driver -v 1.15.0
sudo dkms build -m aries-open-driver -v 1.15.0
sudo dkms install -m aries-open-driver -v 1.15.0
sudo cp 60-aries-open.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Max polled DMA transfer in bytes (`0` forces IRQ mode) |
| `msi_vectors` | `32` | Requested MSI/MSI-X vectors (`1..32`, falls back to `1`) |
| `max_dma_bytes` | `268435456` | Max single DMA alloc/transfer in bytes (default 256 MiB, hard cap 1 GiB) |

## License

`GPL-2.0-only` ([LICENSE](LICENSE), [NOTICE](NOTICE)). Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. Derived from Mobilint `aries-driver 1.15` (`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

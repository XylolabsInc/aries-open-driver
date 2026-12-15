# Origins and Provenance

Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)

`aries-open-driver` is derived from Mobilint `aries-driver` 1.15 (public package `mobilint-aries-driver`, Copyright (c) 2019- Mobilint Inc., GPL kernel module) plus Xylolabs changes, licensed under `GPL-2.0-only`.

## File Provenance

| File | Provenance |
|---|---|
| `uapi/aries_open_uapi.h` | Derived from Mobilint `aries-driver` 1.15 (`aries_driver_ioctl.h` in public package `mobilint-aries-driver`, GPL kernel module; 13 of 29 ioctls also mirrored in `github.com/mobilint/mobilint-device-plugin/pkg/plugin/aries/aries_ioctl.go`), extended by Xylolabs with `FAST_ABI v1` ioctls (`0x80..0x82`). |
| `aries_open.h` | Derived from Mobilint `aries-driver` 1.15 hardware/MMIO register definitions and driver structures, restructured and extended by Xylolabs. |
| `aries_pci.c` | Derived from Mobilint `aries-driver` 1.15 PCIe, MMIO, IRQ, and PMIC telemetry logic, with Xylolabs Linux 5.15 to 7.0 support, hotplug guards, and multi-vector IRQ dispatch. |
| `aries_dma.c` | Derived from Mobilint `aries-driver` 1.15 PLDA SG-DMA engine and user buffer tracking, extended by Xylolabs with polled DMA fast path (`<= 64 KiB`), 16 MiB descriptor segmentation, and RCU buffer tracking. |
| `aries_mm.c` | Derived from Mobilint `aries-driver` 1.15 NPU DDR bank layout and ioctl semantics, reimplemented by Xylolabs with dual red-black trees and per-fd teardown. |
| `aries_core.c` | Derived from Mobilint `aries-driver` 1.15 2-cluster x 5-core scheduling and status/snapshot semantics, extended by Xylolabs with FIFO fairness and batched CQ submission. |
| `aries_hwmon.c` | Derived from Mobilint `aries-driver` 1.15 sysfs telemetry layout, extended by Xylolabs with Linux `hwmon` sensor integration (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`). |
| `aries_cdev.c` | Derived from Mobilint `aries-driver` 1.15 character device file operations and ioctl dispatch, extended by Xylolabs with `FAST_ABI v1` ioctls. |
| `aries_main.c` | Derived from Mobilint `aries-driver` 1.15 PCI module lifecycle and power-management entry points, extended by Xylolabs with IDA minor management and PCI error handlers. |
| `aries_compat.h` | Xylolabs Linux 5.15 to 7.0 kernel API compatibility helpers (`class_create`, `pcim_iomap_region`, `dma_max_mapping_size`, `pci_channel_offline`). |

See [LICENSE](LICENSE) and [NOTICE](NOTICE) for full copyright and GPL-2.0-only terms.

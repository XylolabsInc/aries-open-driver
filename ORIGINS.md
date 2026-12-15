# Origins and Provenance

Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.

`aries-open-driver` is **not** a clean-room implementation. It is derived from Mobilint's public `aries-driver 1.15` Linux kernel module package (`mobilint-aries-driver`, Copyright (c) 2019- Mobilint Inc., GPL kernel module) plus Xylolabs' hardening, `FAST_ABI v1`, IOMMU/DMA safety, and Linux 5.15 to 7.0 compatibility changes. The entire kernel module and its UAPI header remain licensed under `GPL-2.0-only`.

## File Provenance

| File | Provenance |
| --- | --- |
| `uapi/aries_open_uapi.h` | Derived from Mobilint `aries-driver 1.15` (`aries_driver_ioctl.h` in public package `mobilint-aries-driver`; 13 of 29 ioctls also mirrored in `github.com/mobilint/mobilint-device-plugin/pkg/plugin/aries/aries_ioctl.go`), extended by Xylolabs with `FAST_ABI v1` ioctls (`0x80..0x82`) and `max_dma_bytes` reporting. |
| `aries_open.h` | Derived from Mobilint `aries-driver 1.15` hardware and MMIO register definitions and driver structures, restructured and extended by Xylolabs for DMA safety limits, quarantine state, and multi-inode `mmap` tracking. |
| `aries_pci.c` | Derived from Mobilint `aries-driver 1.15` PCIe, MMIO, IRQ, and PMIC telemetry logic, with Xylolabs Linux 5.15 to 7.0 compatibility, BAR2/BAR4 `mmap` revocation, hotplug guards, multi-vector IRQ dispatch, and post-quarantine `pci_reset_function_locked` handling. |
| `aries_dma.c` | Derived from Mobilint `aries-driver 1.15` PLDA SG-DMA engine and user buffer tracking, extended by Xylolabs with polled DMA fast path (`<= 64 KiB`), 16 MiB descriptor segmentation, RCU buffer tracking, per-FD/global pin quotas, `RLIMIT_MEMLOCK` accounting, `dma_chan_stop` quiesce checks, and DMA quarantine graveyard. |
| `aries_mm.c` | Derived from Mobilint `aries-driver 1.15` NPU DDR bank layout and ioctl semantics, reimplemented by Xylolabs with dual red-black trees (`addr_tree`, `size_tree`) and per-FD rhashtable teardown. |
| `aries_core.c` | Derived from Mobilint `aries-driver 1.15` 2-cluster x 5-core scheduling and status/snapshot semantics, extended by Xylolabs with FIFO waiter fairness, batched CQ submission, polling deadline caps, and `core_st` timeout diagnostics. |
| `aries_hwmon.c` | Derived from Mobilint `aries-driver 1.15` sysfs telemetry layout, extended by Xylolabs with Linux `hwmon` sensor integration (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`). |
| `aries_cdev.c` | Derived from Mobilint `aries-driver 1.15` character device file operations and ioctl dispatch, extended by Xylolabs with `FAST_ABI v1` ioctls, compile-time struct size assertions, and `io_sem` removal serialization. |
| `aries_main.c` | Derived from Mobilint `aries-driver 1.15` PCI module lifecycle and power-management entry points, extended by Xylolabs with IDA minor management, `max_dma_bytes` parameter, PCI error handlers, and graveyard release gating on confirmed PCI reset. |
| `aries_compat.h` | Xylolabs Linux 5.15 to 7.0 kernel API compatibility helpers (`class_create`, `dma_max_mapping_size`, `pci_channel_offline`, `kobj_type`, `hwmon` info pointer). |
| `Makefile`, `dkms.conf`, `60-aries-open.rules` | Xylolabs kbuild, DKMS packaging, and udev rule definitions for `aries_open.ko`. |

## Public References

- Mobilint public Linux driver package `mobilint-aries-driver` `1.15` (`https://dl.mobilint.com/apt`, `stable multiverse`).
- Mobilint ARIES documentation (`https://docs.mobilint.com/aries/en/latest/`).
- Mobilint Kubernetes device plugin (`https://github.com/mobilint/mobilint-device-plugin`).
- Linux kernel PCI, DMA, IOMMU, and `hwmon` APIs (`https://docs.kernel.org/`).

See [LICENSE](LICENSE) and [NOTICE](NOTICE) for full copyright and `GPL-2.0-only` terms.

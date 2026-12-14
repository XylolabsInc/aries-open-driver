# Clean-Room Origins and Provenance

Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)

Every source file in `aries-open-driver` is an original clean-room Linux kernel implementation written from scratch under `GPL-2.0-only`.

## Reference Sources

| File | Provenance |
|---|---|
| `uapi/aries_open_uapi.h` | Binary ioctl ABI constants and layout compatible with the public Mobilint ARIES ioctl interface (`github.com/mobilint/mobilint-device-plugin/pkg/plugin/aries/aries_ioctl.go` and the GPL-2.0 Linux kernel driver register/ioctl specification), extended with original `FAST_ABI v1` ioctls (`0x80..0x82`). |
| `aries_compat.h` | Original Linux 5.15 to 7.0 kernel API compatibility helpers (`class_create`, `pcim_iomap_region`, `dma_max_mapping_size`, `pci_channel_offline`). |
| `aries_open.h` | Original driver internal structures and MMIO register address constants for the Mobilint ARIES PCIe endpoint and PLDA DMA bridge. |
| `aries_pci.c` | Original PCIe initialization, BAR mapping, 32-vector/1-vector MSI/MSI-X IRQ dispatch, hotplug-safe MMIO guards, and PMIC telemetry decoding. |
| `aries_dma.c` | Original 4-channel PLDA SG-DMA engine, 16 MiB descriptor segmentation, swiotlb bounce capping, RCU-protected user buffer table, and clean-room polled DMA fast path (`<= 64 KiB`). |
| `aries_mm.c` | Original dual red-black tree NPU DDR bank allocator with per-file-descriptor leak-free teardown and OOM-safe rollback. |
| `aries_core.c` | Original 2-cluster x 5-core FIFO-fair scheduler, debug-counter quiesce verification, batched CQ submission, and process usage snapshots. |
| `aries_hwmon.c` | Original Linux `hwmon` sensor driver (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`) and sysfs attributes. |
| `aries_cdev.c` | Original character device file operations and ioctl dispatcher with error-path rollback. |
| `aries_main.c` | Original PCI driver registration, IDA minor management, PCI error handlers, and power-management callbacks. |

No proprietary user-space runtime headers, binaries, or NDA-restricted documentation were copied, linked, or embedded in this repository.

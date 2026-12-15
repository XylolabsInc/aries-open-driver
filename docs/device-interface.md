# Device Interface: Ioctls, Sysfs, hwmon, and udev

Userspace ABI and host OS interfaces exposed by `aries_open.ko` (`uapi/aries_open_uapi.h`, `aries_cdev.c`, `aries_core.c`, `aries_hwmon.c`, `aries_pci.c`, `aries_main.c`, `60-aries-open.rules`).

`aries-open-driver` is derived from Mobilint's public `aries-driver 1.15` Linux kernel module package (`GPL-2.0-only`) plus Xylolabs' hardening, `FAST_ABI v1`, IOMMU/DMA safety, and Linux 5.15 to 7.0 compatibility changes.

## Character Device Lifecycle (`/dev/aries<N>`)

Each probed PCI function registers `/dev/aries<N>` (`major` dynamically allocated via `alloc_chrdev_region`, minor `0..255` managed by IDA, default devnode mode `0660`) (`source: this repository's source code aries_main.c, aries_cdev.c`).

- Active open (`open("/dev/aries0", O_RDWR)`): allocates per-FD `ddr_allocs` and `dma_ctxs` rhashtables, registers the process TGID in `proc_table`, increments `active_fds`, and on the `0 -> 1` transition (when `active_mmaps == 0`) brings the card out of idle gating by writing `0x0` to `CLK_GATE_SUB` (`0x0103_02018`) and `CLK_GATE_TOP` (`0x0103_02014`), polling `CLOCK_NPU` up to `20 ms` for PLL ramp (`> 100 MHz`), and disabling zero-fan mode.
- Monitor open (`open("/dev/aries0", O_RDONLY | O_SYNC)`): sets `monitor_mode = true`, increments `ref_count.monitor` without waking idle clocks, allows read-only telemetry/info/snapshot ioctls and 32-bit BAR register reads, and rejects mutating ioctls (`-ENOTTY`), writes (`-EACCES`), and `mmap` (`-EACCES`).
- Active close (`aries_cdev_release`): releases snapshots, stops and releases any cores still owned by the FD, frees all per-FD NPU DDR allocations, unpins all per-FD DMA contexts, and when both `active_fds == 0` and `active_mmaps == 0`, re-enables zero-fan mode and gates clocks (`CLK_GATE_TOP = 0x1`, `CLK_GATE_SUB = 0xC`).

## Standard Ioctl ABI (`ARIES_IOC_*`)

Magic byte is `'A'` (`0x41`). All structure sizes are enforced by `BUILD_BUG_ON` in `aries_cdev_init_state()` (`source: this repository's source code uapi/aries_open_uapi.h, aries_cdev.c`; standard numbers derived from Mobilint `aries-driver 1.15`, with 13 of 29 also mirrored in `github.com/mobilint/mobilint-device-plugin`).

| Nr | Macro | Direction / Payload (LP64 bytes) | Monitor FD | Semantics |
| ---: | --- | --- | --- | --- |
| `0` | `ARIES_IOC_RESET` | `_IO` | Rejected | Returns `-ENOTTY` (unimplemented legacy stub) |
| `1` | `ARIES_IOC_DRIVER_INFO` | `_IOR` `struct aries_driver_info` (128 B) | Allowed | PCIe VID/DID/link/slot, FW patch, driver version `1.15.0 rev 1`, git commit ID, FD refcounts |
| `4` | `ARIES_IOC_POST_INFER` | `_IOW` `struct aries_core_selection` (10 B) | Rejected | Direct core trigger (`0x08 -> 0x01 -> 0x00` on `CORE_CONTROL`) |
| `5` | `ARIES_IOC_WAIT_DONE` | `_IOW` `struct aries_core_selection_with_timeout` (24 B) | Rejected | Wait for `NPU_DONE_TOGGLE` completion (IRQ waitq or `<= 60,000 ms` poll fallback) |
| `6` | `ARIES_IOC_GET_SIGNAL_TYPE` | `_IO` -> `long` | Allowed | `0` = `ARIES_SIG_INTERRUPT` (`fw >= 0.12`), `1` = `ARIES_SIG_POLL` |
| `7` | `ARIES_IOC_GET_TEMPERATURE` | `_IO` -> `long` | Allowed | Bus temperature in degrees Celsius (`s8`) |
| `8` | `ARIES_IOC_GET_CLOCK_NPU` | `_IO` -> `long` | Allowed | Active NPU clock in Hz (nominal `1,250,000,000`) |
| `9` | `ARIES_IOC_GET_CLOCK_NOC` | `_IO` -> `long` | Allowed | Active NoC clock in Hz (nominal `1,000,000,000`) |
| `11` | `ARIES_IOC_GET_CRC` | `_IO` -> `long` | Allowed | Firmware CRC / patch word (`0x0103_02074`) |
| `14..17` | `ARIES_IOC_GET_{TOTAL,EXTRA}_{POWER,CURRENT}` | `_IO` -> `long` | Allowed | Total or extra PMIC rail power (`mW`) and current (`mA`) |
| `23` | `ARIES_IOC_GET_MONITOR_INFO` | `_IOWR` `struct aries_core_monitor_req` (48 B) | Allowed | Copies `128 x 10` per-core timestamp ring (`struct time_est`, 24 B each) and ring heads |
| `24` | `ARIES_IOC_POST_INFER_CQ` | `_IOW` `struct aries_core_selection_with_value` (16 B) | Rejected | Command-queue trigger (`0x80` on `CORE_CONTROL`, then `0x88, 0xC1, value, 0x00` on `CORE_CMD_IN`) |
| `25` | `ARIES_IOC_GET_FD_COUNT` | `_IO` -> `long` | Allowed | Count of active (non-monitor) open FDs |
| `28` | `ARIES_IOC_SET_PMIC_ID` | `_IO` (`arg` in `0..2`) | Rejected | Select extra PMIC rail ID (`0..2`) |
| `29` | `ARIES_IOC_GET_PMIC_ID` | `_IO` -> `long` | Allowed | Read selected extra PMIC rail ID |
| `30..31` | `ARIES_IOC_GET_{EXTRA,TOTAL}_VOLTAGE` | `_IO` -> `long` | Allowed | Extra or total PMIC rail voltage (`mV`) |
| `32` | `ARIES_IOC_GET_FAN_DUTY` | `_IO` -> `long` | Allowed | Fan duty cycle (`0..100%`; `0` when fan disabled on `fw >= 1.2.4`) |
| `33` | `ARIES_IOC_LOCK_CORES` | `_IOWR` `struct aries_core_selection_with_mode` (32 B) | Rejected | FIFO-fair core lease (`SINGLE = 0`, `CLUSTER = 1`, `ALL = 2`); returns granted mask and lock counters |
| `34` | `ARIES_IOC_UNLOCK_CORES` | `_IOW` `struct aries_core_selection` (10 B) | Rejected | Stop/quiesce running cores if needed and release lease |
| `35` | `ARIES_IOC_ALLOC_NPU_DDR` | `_IOWR` `aries_memory` (32 B) | Rejected | Allocate contiguous DDR block inside one 4 GiB bank |
| `36` | `ARIES_IOC_FREE_NPU_DDR` | `_IOW` `aries_memory` (32 B) | Rejected | Free owned DDR block by `phy_addr` |
| `37..39` | `ARIES_IOC_{CAPTURE,RELEASE,READ}_SNAPSHOT` | `_IO` / `_IOR` `struct aries_snapshot_result` (24 B) | Allowed | Capture and iterate per-PID inference count and DDR usage snapshot |
| `40` | `ARIES_IOC_GET_TEMPERATURE_MISC` | `_IO` -> `long` | Allowed | Misc board temperature in degrees Celsius (`fw >= 1.2.4`) |
| `41` | `ARIES_IOC_GET_CHIP_ID` | `_IO` -> `long` | Allowed | 2-bit chip ID from `MON_STATUS2` (`fw >= 1.2.4`) |
| `42` | `ARIES_IOC_DMA_ALLOC` | `_IOW` `aries_dma_memory` (32 B) | Rejected | Pin and SG-map a persistent user DMA buffer |
| `43` | `ARIES_IOC_DMA_FREE` | `_IOW` `aries_dma_memory` (32 B) | Rejected | Unpin and release a persistent user DMA buffer |
| `44` | `ARIES_IOC_DMA_TRANSACTION` | `_IOW` `aries_dma_job` (40 B) | Rejected | Submit SG-DMA transfer against a registered user buffer |

## `FAST_ABI v1` Extensions (`0x80..0x82`)

Xylolabs-authored extensions appended in the private `0x80+` range so existing standard ioctl clients remain binary-compatible (`source: this repository's source code uapi/aries_open_uapi.h, aries_cdev.c, aries_core.c, aries_dma.c`).

| Nr | Macro | Payload (LP64 bytes) | Purpose |
| ---: | --- | --- | --- |
| `0x80` | `ARIES_OPEN_IOC_FAST_INFO` | `_IOR` `struct aries_open_fast_info` (72 B) | Reports `abi_version` (`1`), `poll_dma_threshold`, `feature_flags`, `msi_vectors`, `ddr_banks`, `ddr_total_bytes`, `ddr_free_bytes`, `active_fds`, `monitor_fds`, `hwmon_registered`, and `max_dma_bytes` (at byte offset 52) |
| `0x81` | `ARIES_OPEN_IOC_DMA_POLL` | `_IOW` `struct aries_open_dma_poll_job` (40 B) | Submits DMA with explicit `poll_timeout_us` (clamped `<= 100,000 us`) and `ARIES_OPEN_DMA_FORCE_POLL` / `ARIES_OPEN_DMA_FORCE_IRQ` flags |
| `0x82` | `ARIES_OPEN_IOC_SUBMIT_BATCH` | `_IOWR` `struct aries_open_cq_batch` (528 B) | Submits up to `32` `struct aries_open_cq_op` entries (`core_mask`, `cq_value`, `ARIES_OPEN_OP_USE_CQ`, `ARIES_OPEN_OP_WAIT_DONE`, `timeout_ms`) in one ioctl |

Feature bits returned in `aries_open_fast_info.feature_flags`:

| Bit | Constant | Meaning |
| ---: | --- | --- |
| `0` | `ARIES_OPEN_FEAT_POLLED_DMA` | Polled DMA fast path compiled in |
| `1` | `ARIES_OPEN_FEAT_BATCH_CQ` | Batched CQ submission ioctl available |
| `2` | `ARIES_OPEN_FEAT_HWMON` | Linux `hwmon` device registered |
| `3` | `ARIES_OPEN_FEAT_MSIX_MULTI` | 32-vector MSI/MSI-X active (`irq_vectors >= 32`) |
| `4` | `ARIES_OPEN_FEAT_HOTPLUG_SAFE` | Surprise-removal and PCIe error handlers active |

## Core Sequence Mapping and Interrupts

The 10-element `cores[10]` boolean array maps flat sequence indices to `(cluster, hw_core)` as follows (`source: this repository's source code aries_open.h, aries_core.c, aries_hwmon.c`):

| Flat `seq` | Cluster | Hardware `hw_core` | Role | Sysfs path |
| ---: | ---: | ---: | --- | --- |
| `0` | `0` | `8` | Cluster 0 global coordinator | `npus/cluster_0/core_8` |
| `1..4` | `0` | `0..3` | Cluster 0 local compute cores `0..3` | `npus/cluster_0/core_0..3` |
| `5` | `1` | `8` | Cluster 1 global coordinator | `npus/cluster_1/core_8` |
| `6..9` | `1` | `0..3` | Cluster 1 local compute cores `0..3` | `npus/cluster_1/core_0..3` |

- `ARIES_LOCK_CORE_SINGLE`: selects local cores only (`1..4`, `6..9`), grants one free core in FIFO waiter order.
- `ARIES_LOCK_CORE_CLUSTER`: requires the cluster global bit plus all 4 local bits (`{0..4}` and/or `{5..9}`), grants one free cluster atomically.
- `ARIES_LOCK_CORE_ALL`: requires all 10 bits, grants both clusters atomically.
- Completion interrupts: PLDA host interrupt mask `ARIES_IMASK_HOST_ACTIVE` enables DMA done (`bits 3:0`), DMA error (`bits 11:8`), and NPU done (`bit 24`). In 32-vector MSI/MSI-X mode, vectors `0..3` and `8..11` handle DMA directly and vector `24` wakes the threaded NPU handler; in 1-vector mode, vector `0` dispatches all sources. `aries_core_irq_notify()` XORs `NPU_DONE_TOGGLE` (`0x0103_0207C`) against `npu_done_prev` to detect finished cores.

## Linux `hwmon` Sensors and PMIC Decoders

`aries_hwmon.c` registers a standard Linux `hwmon` device named `aries_open` under the PCI device (`/sys/bus/pci/devices/<BDF>/hwmon/hwmon<N>/`) (`source: this repository's source code aries_hwmon.c, aries_pci.c`).

| `hwmon` attribute | Label | Units | Source register / formula |
| --- | --- | --- | --- |
| `temp1_input` .. `temp4_input` | `bus`, `npu_ne`, `memory`, `pcie` | millidegrees C | `MON_STATUS` (`fw >= 1.2.4`) or `MON_CONTROL` (`bus`/`npu_ne` only on `fw < 1.2.4`), `raw * 1000` |
| `in0_input`, `in1_input` | `total`, `extra` | millivolts | PMIC decoder (`ARIES_PWR_MV`) |
| `curr1_input`, `curr2_input` | `total`, `extra` | milliamperes | PMIC decoder (`ARIES_PWR_MA`) |
| `power1_input`, `power2_input` | `total`, `extra` | microwatts | PMIC decoder (`ARIES_PWR_MW * 1000`) |
| `pwm1` | - | `0..255` | `clamp(fan_duty_pct * 255 / 100, 0, 255)` |

### Supported PMIC / Regulator Encodings

`aries_tel_power()` reads two 32-bit registers (`POWER_TOTAL_{0,1}` or `POWER_EXTRA_{0,1}`) containing `(power_raw, voltage_raw, current_raw, mfg_id)` and decodes six regulator IDs on firmware `>= 1.1` (`source: this repository's source code aries_pci.c`):

| `mfg_id` | Regulator | Power (`mW`) | Voltage (`mV`) | Current (`mA`) |
| --- | --- | --- | --- | --- |
| `0x5449` | INA226 rev A | `power_raw * 25` | `(voltage_raw * 125) / 100` | `current_raw` |
| `0x2260` | INA226 rev B | `(V * I * 4595) / 10,000,000` | `(voltage_raw * 125) / 100` | `(current_raw * 3676) / 10,000` |
| `0x2586` | MP2886 | `power_raw * 500` | `voltage_raw` | `current_raw * 250` |
| `0xA480` | INA234 | `((V>>4) * (I>>4) * 15058) / 100,000` | `((voltage_raw>>4) * 256) / 10` | `((current_raw>>4) * 5882) / 1,000` |
| `0x49D2` | ISL68220 | `(voltage_raw * current_raw) / 10` | `voltage_raw` | `current_raw * 100` |
| `0x546E` | TPS546E25 | `(voltage_raw * ma_linear11) / 1000` | `voltage_raw` | Signed 11-bit mantissa + 5-bit exponent (`Linear11`) |

Firmware version layout boundary: `fw_is_pre_1_2_4()` inspects `FW_VERSION` (`major << 16 | minor`) and `FW_CRC` (`0xCCCCxxxx` patch field). Firmware `1.2.4` and newer (including `1.2.5` and `1.2.8`) use `MON_STATUS`, `MON_STATUS2`, and `MON_CONTROL2` for all four temperature channels, `temp_misc`, `fan_enabled`, `throttle_level`, `chip_id`, and `pmic_extra`.

## Sysfs Hierarchy

Under `/sys/class/aries/aries<N>/` (all read-only `0444`) (`source: this repository's source code aries_hwmon.c`):

| Path | Value |
| --- | --- |
| `device_type`, `product_type`, `board_type` | Unsigned card identity fields from `aries_driver_info.card` |
| `dram_capacity` | On-card DRAM capacity in GiB (`1 << (dram_type + 1)`) |
| `power_total`, `power_npu` | Total card and extra/NPU rail power in `mW` |
| `clock_npu`, `clock_bus` | NPU and NoC clocks in `Hz` |
| `temperature` | Bus temperature in degrees Celsius |
| `version`, `crc` | Raw 32-bit `FW_VERSION` and `FW_CRC` words |
| `fast_abi_version` | `1` |
| `npus/cluster_<0..1>/core_<8,0..3>/state` | `0` = idle, `1` = running, `2` = done |
| `npus/cluster_<0..1>/core_<8,0..3>/nr_infers` | Monotonic inference counter for that core slot |

## Module Parameters and udev Permissions

Module parameters live under `/sys/module/aries_open/parameters/` (`source: this repository's source code aries_main.c`):

| Parameter | Mode | Default | Range / Behavior |
| --- | --- | ---: | --- |
| `poll_dma_threshold` | `0644` | `65536` | Polled DMA threshold in bytes; `0` disables polling |
| `msi_vectors` | `0444` | `32` | Requested MSI/MSI-X count (`1..32`); if the platform grants `2..31`, falls back cleanly to `1` |
| `max_dma_bytes` | `0644` | `268435456` | Single-transfer byte limit; clamped to `[PAGE_SIZE, 1 GiB]` |

The shipped udev rule (`60-aries-open.rules`) sets:

```udev
SUBSYSTEM=="aries", KERNEL=="aries[0-9]*", MODE="0660", GROUP="render"
```

Because `/dev/aries<N>` grants DMA and BAR4 write access, multi-tenant hosts can tighten isolation by changing `GROUP="render"` to a dedicated system group (for example `GROUP="aries"`) and adding only authorized operators to that group.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# Device interface

## Device node

Each card has one node, `/dev/aries<N>` (mode `0660`, group `render`).

| Open mode | Use |
| --- | --- |
| `O_RDWR` | Run models. While such a file or a BAR mapping is open, the card's clocks stay on. |
| `O_RDONLY \| O_SYNC` | Monitor. Telemetry, info and snapshot ioctls and 32-bit register reads work; everything else fails with `-ENOTTY` or `-EACCES`. |

`O_SYNC` alone makes a file a monitor. A file opened with `O_RDONLY` but without `O_SYNC` can do everything that `O_RDWR` can, except `write` and writable mappings.

In a monitor file, read only the registers from `0x0_1030_2000` to `0x0_1030_3000`. The other registers and the on-chip memory may have no clock while no program has the card open. Reading them then may hang the host, and the driver doesn't refuse it.

Closing a file stops its cores and frees its locks, card memory and DMA buffers. After a DMA fault the driver keeps the memory until the card has been reset ([quarantine](memory-map-and-dma.md#dma-quarantine)).

## Standard ioctls

The numbers and structures are in [`uapi/aries_open_uapi.h`](../uapi/aries_open_uapi.h) (magic `'A'`) and compatible with Mobilint's driver 1.15.

| Nr | Macro | Monitor | Meaning |
| ---: | --- | --- | --- |
| `0` | `ARIES_IOC_RESET` | no | Not implemented, returns `-ENOTTY` |
| `1` | `ARIES_IOC_DRIVER_INFO` | yes | Card and PCIe IDs, driver version, open file counts |
| `4` | `ARIES_IOC_POST_INFER` | no | Start the program on the selected cores |
| `5` | `ARIES_IOC_WAIT_DONE` | no | Wait for the selected cores, with a timeout in ms |
| `6` | `ARIES_IOC_GET_SIGNAL_TYPE` | yes | `0`: interrupts, `1`: polling |
| `7`, `40` | `ARIES_IOC_GET_TEMPERATURE`, `_MISC` | yes | Bus and board temperature (C) |
| `8`, `9` | `ARIES_IOC_GET_CLOCK_NPU`, `_NOC` | yes | Clocks (Hz) |
| `11` | `ARIES_IOC_GET_CRC` | yes | Firmware CRC word |
| `14` to `17` | `ARIES_IOC_GET_{TOTAL,EXTRA}_{POWER,CURRENT}` | yes | Power (mW) and current (mA) |
| `30`, `31` | `ARIES_IOC_GET_{EXTRA,TOTAL}_VOLTAGE` | yes | Voltage (mV) |
| `28`, `29` | `ARIES_IOC_SET_PMIC_ID`, `ARIES_IOC_GET_PMIC_ID` | get only | Which rail `EXTRA` reads (`0` to `2`) |
| `23` | `ARIES_IOC_GET_MONITOR_INFO` | yes | Start and end times of the last 128 runs per core |
| `24` | `ARIES_IOC_POST_INFER_CQ` | no | Start through the core's command queue, with a 32-bit value |
| `25` | `ARIES_IOC_GET_FD_COUNT` | yes | Open non-monitor files |
| `32` | `ARIES_IOC_GET_FAN_DUTY` | yes | Fan duty (0 to 100 %) |
| `33`, `34` | `ARIES_IOC_LOCK_CORES`, `ARIES_IOC_UNLOCK_CORES` | no | Lock one core, one cluster or all cores, in FIFO order. `UNLOCK` stops running cores. |
| `35`, `36` | `ARIES_IOC_ALLOC_NPU_DDR`, `ARIES_IOC_FREE_NPU_DDR` | no | Allocate or free card memory inside one 4 GiB bank |
| `37` to `39` | `ARIES_IOC_{CAPTURE,RELEASE,READ}_SNAPSHOT` | yes | Runs and card memory per process |
| `41` | `ARIES_IOC_GET_CHIP_ID` | yes | Chip number on the board |
| `42`, `43` | `ARIES_IOC_DMA_ALLOC`, `ARIES_IOC_DMA_FREE` | no | Pin or release a user buffer for repeated DMA |
| `44` | `ARIES_IOC_DMA_TRANSACTION` | no | Copy between a user buffer and the card |

`DMA_FREE` ends the registration even when it returns `-EIO` or `-EBUSY`. Keep the buffer allocated in that case and don't call it again.

Ioctls `40` and `41` and the `memory` and `pcie` temperatures need card firmware 1.2.4 or later, power readings 1.1 or later.

## FAST_ABI v1 extensions

| Nr | Macro | Meaning |
| ---: | --- | --- |
| `0x80` | `ARIES_OPEN_IOC_FAST_INFO` | ABI version, feature flags, memory totals, DMA limits, open file counts |
| `0x81` | `ARIES_OPEN_IOC_DMA_POLL` | One DMA transfer with its own polling time (up to 100 ms), or forced to use interrupts |
| `0x82` | `ARIES_OPEN_IOC_SUBMIT_BATCH` | Up to 32 starts in one call; flags `ARIES_OPEN_OP_USE_CQ` and `ARIES_OPEN_OP_WAIT_DONE` per entry |

| Feature bit | Name |
| ---: | --- |
| `0` | `ARIES_OPEN_FEAT_POLLED_DMA` |
| `1` | `ARIES_OPEN_FEAT_BATCH_CQ` |
| `2` | `ARIES_OPEN_FEAT_HWMON` |
| `3` | `ARIES_OPEN_FEAT_MSIX_MULTI` |
| `4` | `ARIES_OPEN_FEAT_HOTPLUG_SAFE` |

## Core numbers

The ioctls number the cores from 0 to 9:

| Number | Core | Sysfs path |
| ---: | --- | --- |
| `0` | Cluster 0, global core | `npus/cluster_0/core_8` |
| `1` to `4` | Cluster 0, local cores 0 to 3 | `npus/cluster_0/core_0` to `core_3` |
| `5` | Cluster 1, global core | `npus/cluster_1/core_8` |
| `6` to `9` | Cluster 1, local cores 0 to 3 | `npus/cluster_1/core_0` to `core_3` |

| Lock mode | Locks |
| --- | --- |
| `ARIES_LOCK_CORE_SINGLE` | One free local core |
| `ARIES_LOCK_CORE_CLUSTER` | One free cluster (`0` to `4` or `5` to `9`) |
| `ARIES_LOCK_CORE_ALL` | All ten cores |

## Sensors (`hwmon`)

Under `/sys/bus/pci/devices/<BDF>/hwmon/hwmon<N>/`:

| Attribute | Label | Unit |
| --- | --- | --- |
| `temp1_input` to `temp4_input` | `bus`, `npu_ne`, `memory`, `pcie` | 0.001 C |
| `in0_input`, `in1_input` | `total`, `extra` | mV |
| `curr1_input`, `curr2_input` | `total`, `extra` | mA |
| `power1_input`, `power2_input` | `total`, `extra` | uW |
| `pwm1` | fan duty | 0 to 255 |

## Sysfs

Read-only, under `/sys/class/aries/aries<N>/`:

| Attribute | Value |
| --- | --- |
| `device_type`, `product_type`, `board_type` | Card identity numbers |
| `dram_capacity` | Card memory (GiB) |
| `power_total`, `power_npu` | Power (mW) |
| `clock_npu`, `clock_bus` | Clocks (Hz) |
| `temperature` | Bus temperature (C) |
| `version`, `crc` | Firmware version (`major << 16 \| minor`) and CRC word |
| `fast_abi_version` | `1` |
| `npus/cluster_<C>/core_<K>/state` | `0` idle, `1` running, `2` done |
| `npus/cluster_<C>/core_<K>/nr_infers` | Runs since the driver was loaded |

## Module parameters and udev

Under `/sys/module/aries_open/parameters/`:

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Largest transfer in bytes that polls instead of waiting for an interrupt; `0` turns polling off. Writable. |
| `msi_vectors` | `32` | MSI/MSI-X vectors to request; `2` to `31` fall back to one. Set at load time. |
| `max_dma_bytes` | `268435456` | Largest single DMA allocation or transfer, up to 1 GiB. Writable. |

`60-aries-open.rules` gives the group `render` access. Whoever can open the node, even only for reading, can read and write all of the card's memory, including the data of other programs. With write access they can also change the card's registers, clock and voltage among them. Give access only to people you trust. On a shared host, use a group of its own (`sudo groupadd --system aries`). `install.sh` overwrites the rule in `/etc/udev/rules.d/`, so put yours in a file that sorts after it, such as `61-aries-local.rules`:

```udev
SUBSYSTEM=="aries", KERNEL=="aries[0-9]*", MODE="0660", GROUP="aries"
```

Then run `sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=aries`.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# Memory map and DMA

The card has the PCI ID `209f:0000`. The register names and addresses are defined in [`aries_open.h`](../aries_open.h).

## BARs

| BAR | Offset | Device address | Contents | `mmap` |
| --- | --- | --- | --- | --- |
| 0 | `0x0` | | Interrupt masks and four DMA channels | no |
| 2 | `0x0FC1_0000` | `0x0_1030_0000` to `0x0_1031_0000` | Core and monitor registers | uncached |
| 4 | `0x0` | `0x1_0000_0000` to `0x1_2000_0000` | On-chip memory | write-combined |

A mapping needs `MAP_SHARED` and a file opened with `O_RDWR`. The driver removes it when the card goes away.

Don't read or write `0x0_1000_0000` to `0x0_1001_0000` through the device file: the driver passes these addresses on to the wrong place.

DMA into `0x1_0900_0000` to `0x1_0A00_0000` and `0x1_1900_0000` to `0x1_1A00_0000` fails with `-EINVAL`, and so does DMA from there. The driver doesn't check other addresses, so use only on-chip memory and card memory.

## Registers the driver uses

Core registers repeat for each cluster (`c * 0x1000`) and core (`k * 0x100`, global core `k = 8`).

| Address | Name | Use |
| --- | --- | --- |
| `0x0_1030_0000` | core status | Read for the timeout message |
| `0x0_1030_0008` | `CONTROL` | `0x01` start, `0x02` stop, `0x08` reset, `0x80` command queue |
| `0x0_1030_000C` | `CMD_IN` | Command queue input |
| `0x0_1030_0010`, `0x0_1030_0028` | `DBG_CFG`, `DBG_DEP` | Read while a core is being stopped |
| `0x0_1030_0938` | cluster `IRQ` | Interrupt status, one per cluster |
| `0x0_1030_2014`, `0x0_1030_2018` | `CLK_GATE_TOP`, `CLK_GATE_SUB` | Clocks on (`0`, `0`) or off (`0x1`, `0xC`) |
| `0x0_1030_2040` to `0x0_1030_204C` | `POWER_EXTRA`, `POWER_TOTAL` | Power sensors |
| `0x0_1030_2050` to `0x0_1030_2068` | `MON_*`, `CLOCK_NPU`, `CLOCK_NOC` | Temperatures, fan, clocks |
| `0x0_1030_2074`, `0x0_1030_2078` | `FW_CRC`, `FW_VERSION` | Firmware CRC word and version |
| `0x0_1030_207C` | `NPU_DONE_TOGGLE` | One bit per core, flips when a run ends |

## Card memory

Card memory starts at `0x8_0000_0000` and is split into 4 GiB banks: four on a 16 GiB card, eight at most.

- One `ARIES_IOC_ALLOC_NPU_DDR` stays inside one bank. A larger model needs one allocation per bank.
- `phy_addr = 0` lets the driver choose the address; another value reserves exactly that address.
- Closing the file frees its memory.

## DMA

Two channels copy to the card and two from it. The driver pins the user pages and splits the transfer into descriptors of up to 16 MiB.

| Call | Pins the buffer | Waits by |
| --- | --- | --- |
| `pread`, `pwrite` at a card address | for this call | size: polling up to `poll_dma_threshold`, then interrupts |
| `ARIES_IOC_DMA_TRANSACTION` | once, with `ARIES_IOC_DMA_ALLOC` | size, as above |
| `ARIES_OPEN_IOC_DMA_POLL` | once, with `ARIES_IOC_DMA_ALLOC` | size, or always interrupts with `ARIES_OPEN_DMA_FORCE_IRQ` |

Copying only part of a registered buffer pins that part again for the call.

A transfer with interrupts times out after 5 s plus 50 ms per MiB, 60 s at most.

| Limit | Value |
| --- | --- |
| One transfer or allocation | 256 MiB (`max_dma_bytes`), 1 GiB at most |
| Pinned per open file | 1 GiB |
| Pinned per card | a quarter of the host's RAM, at least 256 MiB |
| Pinned per process | `RLIMIT_MEMLOCK` (`ulimit -l`) |

aries-open-runtime copies in chunks of `ARIES_DMA_CHUNK_BYTES` (64 MiB by default) through one staging buffer.

## IOMMU

Keep the card alone in its IOMMU group with the type `DMA`, not `identity` or `DMA-FQ`. A faulty transfer then stops at the IOMMU instead of overwriting host memory.

```sh
cat /sys/bus/pci/devices/<BDF>/iommu_group/type   # DMA
```

## DMA quarantine

If a DMA channel doesn't stop within 10 ms, the driver switches off bus mastering, and every further DMA or memory call returns `-EIO`. It keeps the pinned host pages and the card memory, because the card could still write to them.

Unloading the driver resets the PCI function. If the reset works, the memory is released. If it fails, the pages stay pinned until the host is restarted: [power-cycle the host](troubleshooting.md#recovery). When the driver is loaded, it first stops any DMA that is still running.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

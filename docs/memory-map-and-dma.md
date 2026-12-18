<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# Memory map, DDR banks, and DMA

PCIe BAR windows, LPDDR4X bank allocator, PLDA SG-DMA, IOMMU safety, and quarantine recovery in `aries-open-driver` (`aries_open.h`, `aries_pci.c`, `aries_mm.c`, `aries_dma.c`, `aries_main.c`).

## PCIe BAR layout

MLA100 exposes a PCIe 4.0 x8 endpoint (`16 GT/s`, PCI ID `0x209F:0x0000`) with three active memory BARs.

| BAR | Kernel mapping | Required min length | Device physical window | BAR byte offset | Purpose |
| --- | --- | --- | --- | --- | --- |
| BAR0 | `pci_iomap` (UC) | `0x500` | Bridge & DMA regs | `0x0000_0000` | PLDA PCIe bridge IRQ regs (`0x180..0x1B4`), 4 SG-DMA channels (`0x400..0x4FC`) |
| BAR2 | `pci_iomap` (UC) | `0x0FC2_0000` (`BAR_OFF + 0x10000`) | `0x0_1000_0000 .. 0x0_1001_0000` (`SYS_REG`) | `0x0F80_0000` | System regs (32-bit `read`/`write` only; no `mmap`) |
| BAR2 | `pci_iomap` (UC) | `0x0FC2_0000` | `0x0_1030_0000 .. 0x0_1031_0000` (`NPU_REG`) | `0x0FC1_0000` | Core ctl/status/CQ, debug dep counters, clock gates, PMIC/temp, `NPU_DONE_TOGGLE` (`mmap` UC) |
| BAR4 | `ioremap_wc` (WC) | `0x2000_0000` (512 MiB) | `0x1_0000_0000 .. 0x1_2000_0000` (`INTERNAL`) | `0x0000_0000` | On-chip core IMEM, per-core RMI SRAM, cluster internal SRAM (`mmap` WC) |

### Key BAR2 register offsets

Device physical `NPU_REG` window (`0x0_1030_0000`, at `BAR2 + 0x0FC1_0000`):

| Physical address | Name | Purpose |
| --- | --- | --- |
| `0x0_1030_0000 + cl*0x1000 + hc*0x100` | `CORE_STATUS` | Per-core status word (`core_st`) |
| `0x0_1030_0008 + cl*0x1000 + hc*0x100` | `CORE_CONTROL` | Run/stop/reset/CQ (`0x01` start, `0x02` stop, `0x08` soft-reset, `0x80` CQ) |
| `0x0_1030_000C + cl*0x1000 + hc*0x100` | `CORE_CMD_IN` | CQ FIFO write (`0x88`, `0xC1`, `cq_val`, `0x00`) |
| `0x0_1030_0010 + cl*0x1000 + hc*0x100` | `CORE_DBG_CFG` | Debug dep counter bank select (`0x0` run, `0x2` done) |
| `0x0_1030_0028 + idx*4 + cl*0x1000 + hc*0x100` | `CORE_DBG_DEP[0..11]` | 12 per-core debug dep counters sampled during quiesce |
| `0x0_1030_0938 + cl*0x1000` | `CLUSTER_IRQ` | Per-cluster IRQ status/clear |
| `0x0_1030_2014` / `0x0_1030_2018` | `CLK_GATE_TOP` / `CLK_GATE_SUB` | Active (`0x0`/`0x0`) vs idle clock gating (`0x1`/`0xC`) |
| `0x0_1030_2040..0x0_1030_204C` | `POWER_EXTRA_{0,1}` / `POWER_TOTAL_{0,1}` | Dual-word PMIC sensor regs |
| `0x0_1030_2050..0x0_1030_2068` | `MON_CONTROL2`, `MON_STATUS{,2}`, `CLOCK_{NPU,NOC}`, `MON_CONTROL` | Clocks, temps, fan duty, throttle level, chip ID, extra PMIC selector |
| `0x0_1030_2074` / `0x0_1030_2078` | `FW_CRC` / `FW_VERSION` | Patch/CRC (`0xCCCCxxxx`), `(major << 16) \| minor` |
| `0x0_1030_207C` | `NPU_DONE_TOGGLE` | 10-bit completion toggle bitmap (bit `seq` flips on finish) |

### Key BAR4 internal windows

Internal SRAM window from `0x1_0000_0000` (all observed NPU physical addresses fit in 36 bits, `<= 0xF_FFFF_FFFF`; DMA bank fields carry bits `35:32`):

| Physical range | Region | Host DMA | Host `mmap` (WC) |
| --- | --- | --- | --- |
| `0x1_0080_0000 + core*0x0100_0000` | Cluster 0 local core `0..3` IMEM | Allowed (`pwrite`/`DMA`) | Allowed |
| `0x1_00C0_0000 + core*0x0100_0000` | Cluster 0 local core `0..3` RMI SRAM | Allowed | Allowed |
| `0x1_0880_0000` / `0x1_08C0_0000` | Cluster 0 global core IMEM / RMI SRAM | Allowed | Allowed |
| `0x1_0900_0000 .. 0x1_0A00_0000` | Cluster 0 L2 SRAM | Rejected (`-EINVAL`) | Within BAR4 window |
| `0x1_1080_0000 + core*0x0100_0000` | Cluster 1 local core `0..3` IMEM | Allowed | Allowed |
| `0x1_10C0_0000 + core*0x0100_0000` | Cluster 1 local core `0..3` RMI SRAM | Allowed | Allowed |
| `0x1_1880_0000` / `0x1_18C0_0000` | Cluster 1 global core IMEM / RMI SRAM | Allowed | Allowed |
| `0x1_1900_0000 .. 0x1_1A00_0000` | Cluster 1 L2 SRAM | Rejected (`-EINVAL`) | Within BAR4 window |

`aries_dma.c` rejects host DMA overlapping Cluster 0 or 1 L2 SRAM (`is_l2sram_overlap`) with `-EINVAL`; 4-byte BAR access (`aries_pci_bar_rw`) and BAR4 `mmap` still reach that range.

## On-card DDR banks and allocator

LPDDR4X starts at `ARIES_DRAM_BASE_ADDR = 0x8_0000_0000` in `4 GiB` (`0x1_0000_0000`) banks.

- Bank count: `num_banks = clamp((1 << (card.dram_type + 1)) / 4, 1, 8)` (`ARIES_MAX_DDR_BANKS = 8`). A 16 GiB MLA100 exposes 4 banks (`0x8_0000_0000..0xB_FFFF_FFFF`). Driver supports up to 8 banks (`32 GiB`), while `aries-open-runtime` caps at 4 banks (`16 GiB`).
- Dual RB-tree allocator (`aries_mm.c`): each bank maintains `addr_tree` (O(log N) coalescing and fixed reservations) and `size_tree` (`dup_list`, best-fit). Allocations pre-allocate `spare_fblk` so free and crash teardown cannot fail coalescing under memory pressure.
- Single-bank rule: one `ARIES_IOC_ALLOC_NPU_DDR` stays inside one `4 GiB` bank. Non-zero `phy_addr` reserves an exact address; `0` picks best-fit across banks aligned to `1ULL << byte_alignment`. Models exceeding `4 GiB` allocate per bank and relocate instructions in userspace.
- Per-FD ownership: tracked in `afp->ddr_allocs` (`rhashtable` by `phy_addr`), returning an opaque monotonic `req.handle`. Close or crash frees all owned blocks via `aries_mm_free_all`.

## PLDA scatter-gather DMA engine

BAR0 exposes 4 PLDA SG-DMA channels at `ARIES_BREG_DMA_BASE = 256` (`0x400`), stride 16 dwords (`0x40` bytes):

| Channel | Direction | Interface routing | Selection policy |
| --- | --- | --- | --- |
| `ch0`, `ch2` | `DMA_TO_DEVICE` (Host to Card) | `SRC = PCI (0x0)` -> `DST = AXI_MST0 (0x4)` | Round-robin (`tx_rr`) |
| `ch1`, `ch3` | `DMA_FROM_DEVICE` (Card to Host) | `SRC = AXI_MST0 (0x4)` -> `DST = PCI (0x0)` | Round-robin (`rx_rr`) |

### Descriptor chain and transfer paths

1. `pin_user_pages_fast(..., FOLL_LONGTERM)` pins user pages and charges `RLIMIT_MEMLOCK` via `account_locked_vm`.
2. `sg_alloc_table_from_pages_segment` builds an SG table capped by `dma_max_mapping_size` (`dma_max_seg`), mapped via `dma_map_sg`.
3. `alloc_and_build_descs` splits SG entries over `16 MiB` (`ARIES_DMA_MAX_DESC_BYTES`) into 32-byte `struct aries_dma_sg_desc` entries in coherent `PAGE_SIZE` pages (`128` per 4 KiB page), linked via `(next_addr & ~0x1F) | 0x12 | eoc`, followed by `dma_wmb()`.
4. Polled fast path runs when `!force_irq`, `poll_dma_threshold > 0`, and `mapped_bytes <= poll_dma_threshold` (default `65,536` B): omits IRQ bits in `DREG_CONTROL`, polls `DREG_STATUS` (`LEN_OK = BIT(0)`, `EOC_OK = BIT(2)`, `STOPPED = BIT(6)`, errors `0x000F_0FA8`) with `cpu_relax()` to `50 us`, `cond_resched()` to `500 us`, and `usleep_range(20, 50)` up to `min(poll_timeout_us, 100,000)` us (default `20,000` us). Larger transfers enable `ARIES_DMA_IRQ_END | ARIES_DMA_IRQ_ERR` (`ARIES_DMA_IRQ_IF_PCI`) and wait on `dma_chans[chan].waitq` with timeout `min(5000 ms + 50 ms * MiB, 60000 ms)`.
5. `ARIES_IOC_DMA_ALLOC` pins persistent buffers once in `afp->dma_ctxs` (RCU `rhashtable`) for zero-repin transfers (subrange calls create temporary mappings charged against pin quotas). `pread`/`pwrite` at offset `>= 0x8_0000_0000` (or `INTERNAL` with `count != 4`) runs `aries_dma_direct_rw`, pinning only for that call.

## Pinning quotas and runtime chunking

| Limit | Value | Scope | Control / visibility |
| --- | --- | --- | --- |
| Single-transfer default | `256 MiB` (`ARIES_DMA_MAX_XFER_DEFAULT`) | Per DMA alloc or transfer | Module param `max_dma_bytes` (0644), `FAST_INFO.max_dma_bytes` |
| Single-transfer hard cap | `1 GiB` (`ARIES_DMA_MAX_XFER_HARD`) | Per DMA alloc or transfer | Compile-time clamp in `aries_dma_max_single_bytes()` |
| Per-FD pinned cap | `1 GiB` (`ARIES_DMA_MAX_FD_PINNED`) | Sum of active pins on one FD | Compile-time constant |
| Global pinned cap | `max(totalram / 4, 256 MiB)` | Sum of active pins on device | Dynamic from `totalram_pages()` (not in UAPI) |
| Process `RLIMIT_MEMLOCK` | Host ulimit | Per process (`mm_struct`) | Enforced via `account_locked_vm()` |

`aries-open-runtime` splits large uploads/downloads into `<= 64 MiB` chunks (`ARIES_DMA_CHUNK_BYTES`, default `64 MiB`) using one reusable page-aligned staging buffer.

## IOMMU `DMA` mode, quarantine, and PCI reset

Keep the card in a singleton IOMMU group in strict `DMA` mode (`/sys/kernel/iommu_groups/<N>/type == DMA`), not `identity` or `DMA-FQ`, so stray bus-master DMA faults at the IOMMU instead of corrupting host RAM.

After every transfer (completion, timeout, signal, or error), `dma_submit()` calls `dma_chan_stop(adev, chan, !completed)`:

1. Clears `DREG_CONTROL` bit 0 and polls up to `10 ms` (`ARIES_DMA_STOP_TIMEOUT_MS`). On abort (`aborting && was_running`), only `ARIES_DMA_STATUS_STOPPED` (bit 6) proves hardware halted.
2. If `dma_chan_stop()` fails to prove quiesce (or returns `-ENODEV` while connected), `dma_mark_dead()` sets `dma_quarantined = 1`, `dma_dead = 1`, and calls `pci_clear_master(pdev)`. Subsequent DMA calls return `-EIO`, and active mappings stay pinned in `adev->dma_graveyard` (or `ctx->quarantined = true`) so host pages are not reused while DMA state is unconfirmed.
3. On remove (`aries_pci_hw_cleanup`), if `dma_quarantined` is set and the function is online, the driver calls `pci_reset_function_locked(pdev)`. If reset succeeds, `aries_device_release()` drains `dma_graveyard`; if reset fails, mappings stay leaked until a cold power cycle.
4. On probe (`aries_pci_hw_init`), the driver masks IRQs and runs `aries_dma_stop_all()` before `pci_set_master()`. If leftover DMA fails to quiesce, probe tries `pci_reset_function_locked(pdev)` and retries once; if still active, probe returns `-EIO`.

## BAR `mmap` safety and revocation

`aries_pci_mmap_bar()` allows `VM_SHARED` mappings of BAR2 `NPU_REG` (`0x0_1030_0000..0x0_1031_0000`, `pgprot_noncached`) and BAR4 `INTERNAL` (`0x1_0000_0000..0x1_2000_0000`, `pgprot_writecombine`, matching `ioremap_wc` for x86 PAT consistency). `SYS_REG` (`0x0_1000_0000`) and monitor FDs (`O_SYNC`) are rejected (`-EINVAL` / `-EACCES`). Mapped inodes sit in `adev->mmap_inodes` via `igrab`, live VMAs keep `active_mmaps > 0` so clocks stay awake after FD close, and device removal revokes user PTEs via `unmap_mapping_range()` in `aries_pci_revoke_mmaps()` without holding `io_sem` inside `mmap`.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

# Memory Map, DDR Banks, and DMA

Hardware address windows, on-card LPDDR4X bank management, PLDA scatter-gather DMA, IOMMU safety, and quarantine recovery implemented in `aries-open-driver` (`aries_open.h`, `aries_pci.c`, `aries_mm.c`, `aries_dma.c`, `aries_main.c`).

`aries-open-driver` is derived from Mobilint's public `aries-driver 1.15` Linux kernel module package (`GPL-2.0-only`) plus Xylolabs' hardening, `FAST_ABI v1`, IOMMU/DMA safety, and Linux 5.15 to 7.0 compatibility changes.

## PCIe BAR Layout

Mobilint MLA100 exposes a PCIe 4.0 x8 endpoint (`16 GT/s`, PCI ID `0x209F:0x0000`) with three active memory BARs (`source: this repository's source code aries_open.h, aries_pci.c; public Mobilint MLA100 User Guide v3.1`).

| BAR | Kernel mapping | Required min length | Device physical window | BAR byte offset | Purpose |
| --- | --- | --- | --- | --- | --- |
| BAR0 | `pci_iomap` (UC) | `0x500` | Bridge & DMA regs | `0x0000_0000` | PLDA PCIe bridge IRQ registers (`0x180..0x1B4`) and 4 SG-DMA channels (`0x400..0x4FC`) |
| BAR2 | `pci_iomap` (UC) | `0x00FC_20000` (`BAR_OFF + 0x10000`) | `0x0_1000_0000 .. 0x0_1001_0000` (`SYS_REG`) | `0x00F8_00000` | System registers (`read`/`write` 32-bit only; excluded from `mmap`) |
| BAR2 | `pci_iomap` (UC) | `0x00FC_20000` | `0x0_1030_0000 .. 0x0_1031_0000` (`NPU_REG`) | `0x00FC_10000` | Core control/status/CQ, debug dependency counters, clock gates, PMIC/temp telemetry, `NPU_DONE_TOGGLE` (`mmap` UC allowed) |
| BAR4 | `ioremap_wc` (WC) | `0x2000_0000` (512 MiB) | `0x1_0000_0000 .. 0x1_2000_0000` (`INTERNAL`) | `0x0000_0000` | On-chip core IMEM, per-core RMI SRAM, and cluster internal SRAM (`mmap` WC allowed) |

### Key BAR2 Register Offsets

Addresses below are in the device physical `NPU_REG` window (`0x0103_00000`, mapped at `BAR2 + 0x00FC_10000`) (`source: this repository's source code aries_open.h, aries_pci.c`).

| Physical address | Name | Purpose |
| --- | --- | --- |
| `0x0103_00000 + cl*0x1000 + hc*0x100` | `CORE_STATUS` | Per-core status word (`core_st`) |
| `0x0103_00008 + cl*0x1000 + hc*0x100` | `CORE_CONTROL` | Run/stop/reset/CQ-enable (`0x01` start, `0x02` stop, `0x08` soft-reset, `0x80` CQ mode) |
| `0x0103_0000C + cl*0x1000 + hc*0x100` | `CORE_CMD_IN` | Command-queue FIFO write register (`0x88`, `0xC1`, `cq_val`, `0x00`) |
| `0x0103_00010 + cl*0x1000 + hc*0x100` | `CORE_DBG_CFG` | Debug dependency counter bank select (`0x0` run, `0x2` done) |
| `0x0103_00028 + idx*4 + cl*0x1000 + hc*0x100` | `CORE_DBG_DEP[0..11]` | 12 per-core debug dependency counters sampled during quiesce |
| `0x0103_00938 + cl*0x1000` | `CLUSTER_IRQ` | Per-cluster interrupt status/clear register |
| `0x0103_02014` / `0x0103_02018` | `CLK_GATE_TOP` / `CLK_GATE_SUB` | Active (`0x0`/`0x0`) vs idle clock gating (`0x1`/`0xC`) |
| `0x0103_02040..0x0103_0204C` | `POWER_EXTRA_{0,1}` / `POWER_TOTAL_{0,1}` | Dual-word PMIC sensor registers |
| `0x0103_02050..0x0103_02068` | `MON_CONTROL2`, `MON_STATUS{,2}`, `CLOCK_{NPU,NOC}`, `MON_CONTROL` | Clocks, temperatures, fan duty, throttle level, chip ID, extra PMIC selector |
| `0x0103_02074` / `0x0103_02078` | `FW_CRC` / `FW_VERSION` | Firmware patch/CRC (`0xCCCCxxxx` encodes patch) and `(major << 16) | minor` |
| `0x0103_0207C` | `NPU_DONE_TOGGLE` | 10-bit completion toggle bitmap (bit `seq` flips when core `seq` finishes) |

### Key BAR4 Internal Windows

`BAR4` exposes the 40-bit internal SRAM address space starting at `0x1_0000_0000` (`source: this repository's source code aries_open.h; public HF .mxq inspection`):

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

`aries_dma.c` explicitly rejects any host DMA overlapping Cluster 0 or Cluster 1 L2 SRAM (`is_l2sram_overlap`) with `-EINVAL`.

## On-Card DDR Banks and Allocator

ARIES addresses on-card LPDDR4X starting at `ARIES_DRAM_BASE_ADDR = 0x8_0000_0000` in `4 GiB` (`0x1_0000_0000`) banks (`source: this repository's source code aries_open.h, aries_mm.c`).

- Bank count derivation: `num_banks = clamp((1 << (card.dram_type + 1)) / 4, 1, 8)`. A 16 GiB MLA100 exposes 4 banks (`0x8_0000_0000`, `0x9_0000_0000`, `0xA_0000_0000`, `0xB_0000_0000`); a 32 GiB card can expose up to 8 banks (`0x8_0000_0000 .. 0xF_FFFF_FFFF`).
- Dual red-black tree allocator (`aries_mm.c`): each bank maintains an `addr_tree` (unique keys, for O(log N) coalescing and fixed-address reservations) and a `size_tree` (duplicate keys allowed via `dup_list`, for best-fit allocation). Every allocated block pre-allocates a `spare_fblk` node so `free` and crash teardown cannot fail coalescing under memory pressure.
- Single-bank-per-allocation rule: a single `ARIES_IOC_ALLOC_NPU_DDR` call allocates a contiguous span inside one `4 GiB` bank. Passing a non-zero `phy_addr` reserves an exact physical address in the matching bank; passing `phy_addr = 0` performs best-fit search across banks with `1ULL << byte_alignment` alignment.
- Multi-bank models: workloads exceeding `4 GiB` (such as `Llama-3.1-8B-Instruct` at `7,550.8 MiB` or `skt/A.X-3.1-Light` W8A8 at `6,546.94 MiB`) issue separate per-bank allocations (e.g., Bank 0 + Bank 1, or all 4 banks for 225 resident subgraphs) and relocate instruction addresses per bank in userspace (`source: aries-open-runtime memory.rs; npu-benchmarks data/mobilint-mla100.csv`).
- Per-FD ownership: every allocation is tracked in `afp->ddr_allocs` (`rhashtable` keyed by `phy_addr`) and returns an opaque monotonic ID in `req.handle` (never a kernel pointer). Closing the file descriptor or process crash releases all owned DDR blocks in `aries_mm_free_all`.

## PLDA Scatter-Gather DMA Engine

BAR0 exposes 4 PLDA SG-DMA channels at bridge register offset `ARIES_BREG_DMA_BASE = 256` (`0x400`), stride 16 dwords (`0x40` bytes) per channel (`source: this repository's source code aries_open.h, aries_dma.c`):

| Channel | Direction | Interface routing | Selection policy |
| --- | --- | --- | --- |
| `ch0`, `ch2` | `DMA_TO_DEVICE` (Host to Card) | `SRC = PCI (0x0)` -> `DST = AXI_MST0 (0x4)` | Round-robin via `tx_rr` |
| `ch1`, `ch3` | `DMA_FROM_DEVICE` (Card to Host) | `SRC = AXI_MST0 (0x4)` -> `DST = PCI (0x0)` | Round-robin via `rx_rr` |

### Descriptor Chain and Transfer Paths

1. `pin_user_pages_fast(..., FOLL_LONGTERM)` pins user pages and accounts them against the process `RLIMIT_MEMLOCK` via `account_locked_vm`.
2. `sg_alloc_table_from_pages_segment` builds an SG table bounded by `dma_max_mapping_size` (`dma_max_seg`), mapped through `dma_map_sg` (IOMMU-safe).
3. `alloc_and_build_descs` splits any SG entry larger than `16 MiB` (`ARIES_DMA_MAX_DESC_BYTES`) into 32-byte `struct aries_dma_sg_desc` entries stored in coherent `PAGE_SIZE` descriptor pages (`128` descriptors per 4 KiB page), linked via `(next_addr & ~0x1F) | 0x12 | eoc`, followed by `dma_wmb()`.
4. Polled fast path vs IRQ path:
   - Polled mode activates when `!force_irq`, `poll_dma_threshold > 0`, and `mapped_bytes <= poll_dma_threshold` (default `65,536` bytes). The driver omits DMA IRQ enable bits in `DREG_CONTROL`, polls `DREG_STATUS` (`LEN_OK = BIT(0)`, `EOC_OK = BIT(2)`, `STOPPED = BIT(6)`, errors `0x000F_0FA8`), uses `cpu_relax()` for the first `50 us`, `cond_resched()` up to `500 us`, and `usleep_range(20, 50)` thereafter up to `min(poll_timeout_us, 100_000)` us (default `20,000` us).
   - IRQ mode enables `ARIES_DMA_IRQ_END | ARIES_DMA_IRQ_ERR` routed to `PCI` (`ARIES_DMA_IRQ_IF_PCI`) and sleeps on `dma_chans[chan].waitq` with timeout `min(5000 ms + 50 ms * MiB, 60000 ms)`. Completion is always confirmed directly from `DREG_STATUS` before reporting success.
5. Persistent buffers vs direct I/O:
   - `ARIES_IOC_DMA_ALLOC` pins a user buffer once in `afp->dma_ctxs` (RCU-protected `rhashtable`) for repeated zero-repin `ARIES_IOC_DMA_TRANSACTION` / `ARIES_OPEN_IOC_DMA_POLL` calls. Submitting a subrange (`byte_offset != 0` or `byte_size != ctx->byte_size`) creates a temporary mapping charged against pin quotas for that call.
   - `pread`/`pwrite` at file offset `>= 0x8_0000_0000` (or `INTERNAL` with `count != 4`) invokes `aries_dma_direct_rw`, pinning for the duration of the single call.

## Pinning Quotas and Runtime Chunking

`aries-open-driver` enforces four independent safety ceilings on host memory pinning (`source: this repository's source code aries_open.h, aries_dma.c`):

| Limit | Value | Scope | Control / Visibility |
| --- | --- | --- | --- |
| Single-transfer default | `256 MiB` (`ARIES_DMA_MAX_XFER_DEFAULT`) | Per DMA alloc or transfer | Module param `max_dma_bytes` (0644), reported in `FAST_INFO.max_dma_bytes` |
| Single-transfer hard cap | `1 GiB` (`ARIES_DMA_MAX_XFER_HARD`) | Per DMA alloc or transfer | Compile-time clamp in `aries_dma_max_single_bytes()` |
| Per-FD pinned cap | `1 GiB` (`ARIES_DMA_MAX_FD_PINNED`) | Sum of active pins on one FD | Compile-time constant |
| Global pinned cap | `max(totalram / 4, 256 MiB)` | Sum of active pins on device | Dynamic from `totalram_pages()` (not exposed in UAPI) |
| Process `RLIMIT_MEMLOCK` | Host ulimit | Per process (`mm_struct`) | Enforced via `account_locked_vm()` |

Because single model weight blobs can exceed `256 MiB` (and subrange calls create temporary pins), `aries-open-runtime` splits large uploads and downloads into `<= 64 MiB` chunks (`ARIES_DMA_CHUNK_BYTES`, default `64 MiB`) using a single reusable page-aligned staging buffer (`source: aries-open-runtime crates/aries-ioctl/src/transfer.rs`).

## IOMMU `DMA` Mode, Quarantine, and PCI Reset

### Strict IOMMU Translation

Run production and validation hosts with the card in a singleton IOMMU group set to strict `DMA` translation (`/sys/kernel/iommu_groups/<N>/type == DMA`), rather than `identity` or `DMA-FQ` (`source: Linux sysfs-kernel-iommu_groups ABI; driver silicon acceptance protocol`). Strict `DMA` translation guarantees that stray device bus-master transactions outside active `dma_map_sg` ranges fault immediately at the IOMMU instead of corrupting unrelated host RAM.

### DMA Quiesce and Quarantine Graveyard

After every DMA transfer (normal completion, timeout, signal, or error), `dma_submit()` calls `dma_chan_stop(adev, chan, !completed)` (`source: this repository's source code aries_dma.c, aries_pci.c, aries_main.c`):

1. If `DREG_CONTROL` bit 0 (enable) is set, the driver clears bit 0 and polls up to `10 ms` (`ARIES_DMA_STOP_TIMEOUT_MS`).
2. When aborting an in-flight channel (`aborting && was_running`), only `ARIES_DMA_STATUS_STOPPED` (bit 6) proves hardware halted the engine.
3. If `dma_chan_stop()` fails to prove quiesce (or returns `-ENODEV` while the PCI device is still connected):
   - `dma_mark_dead()` sets `dma_quarantined = 1`, `dma_dead = 1`, and calls `pci_clear_master(pdev)` immediately so the device cannot issue further PCIe memory requests.
   - All subsequent DMA submissions fail fast with `-EIO`.
   - The active `aries_sg_mapping` is **not** unmapped or unpinned; it moves to `adev->dma_graveyard` (`quarantine_mapping`) or marks `ctx->quarantined = true` so host pages cannot be reused while hardware state is unconfirmed.
4. On driver remove (`aries_pci_hw_cleanup`), if `dma_quarantined` is set and the PCI function is still online, the driver invokes `pci_reset_function_locked(pdev)` (avoiding recursive device-lock deadlock during probe/remove).
   - If the reset succeeds, `dma_reset_verified = true`, and `aries_device_release()` drains `dma_graveyard` and unpins all quarantined pages.
   - If the reset fails, `aries_device_release()` intentionally retains the quarantined mappings and logs an error; recover the card with a controlled cold power cycle.
5. On probe (`aries_pci_hw_init`), the driver masks IRQs and runs `aries_dma_stop_all()` **before** `pci_set_master()`. If leftover DMA activity fails to quiesce, probe attempts `pci_reset_function_locked(pdev)` and retries `aries_dma_stop_all()`; if that still fails, probe refuses to enable bus mastering and returns `-EIO`.

## BAR `mmap` Safety and Revocation

`aries_pci_mmap_bar()` allows `VM_SHARED` mappings of two windows (`source: this repository's source code aries_pci.c, aries_cdev.c`):

- `0x0_1030_0000 .. 0x0_1031_0000` (BAR2 `NPU_REG`): mapped non-cached (`pgprot_noncached`).
- `0x1_0000_0000 .. 0x1_2000_0000` (BAR4 `INTERNAL`): mapped write-combining (`pgprot_writecombine`), matching the kernel's `ioremap_wc` so x86 PAT attributes remain consistent.

`SYS_REG` (`0x0_1000_0000`) and monitor-mode FDs (`O_SYNC`) are rejected (`-EINVAL` / `-EACCES`). The driver tracks every mapped inode (including distinct device-node aliases sharing the same major/minor) in `adev->mmap_inodes` via `igrab`, counts live VMAs in `active_mmaps` (`aries_vma_open` / `aries_vma_close`) so clock gating stays active while any mapping survives FD close, and revokes all user PTEs via `unmap_mapping_range()` in `aries_pci_revoke_mmaps()` on device removal without holding `io_sem` inside `mmap` (avoiding `mmap_lock` / `io_sem` lock-order inversion).

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

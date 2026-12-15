# Driver Troubleshooting and Recovery

Diagnostics and recovery procedures for `aries_open.ko` derived from the driver's timeout, quiesce, quarantine, and PCI reset paths (`aries_core.c`, `aries_dma.c`, `aries_pci.c`, `aries_main.c`).

## Core Hang Classes and `core_st` Diagnostics

When `ARIES_IOC_WAIT_DONE` expires without a toggle edge on `NPU_DONE_TOGGLE` (`0x0103_0207C`), `log_wait_timeout_diag()` prints a kernel warning (`source: this repository's source code aries_core.c`):

```text
wait_done timeout seq=<S> (cl<C> hc<H>): toggle=0x... prev=0x... istatus=0x... imask=0x... clk_top=0x... clk_sub=0x... cl_irq=[0x...,0x...] core_st=0x... core_ctl=0x...
```

### Reading the Diagnostic Fields

| Field | Healthy value while running/done | Fault indication |
| --- | --- | --- |
| `toggle` vs `prev` | Bit `seq` differs when the core finished | If bit `seq` already flipped, `aries_core_wait_done` recovers via toggle poll and logs `recovered via toggle poll (missed IRQ)`. If identical, the core never signaled completion. |
| `clk_top`, `clk_sub` | `0x0`, `0x0` while any active FD or VMA is open | Non-zero (`0x1`/`0xC`) indicates the card was still clock-gated when work was posted. |
| `cl_irq` | `0x0` when idle | Non-zero indicates a latched cluster interrupt that `stop_and_quiesce_cores()` clears during core release. |
| `core_st` | Core status word (`0x0103_00000 + cl*0x1000 + hc*0x100`) | Persistent non-idle `core_st` across repeated `STOP` (`0x02`) and soft-reset (`0x08 -> 0x00`) pulses indicates a wedged compute/DMA pipeline inside the core. |
| `core_ctl` | `0x00` (direct) or `0x80` (CQ) | `0xFFFFFFFF` indicates the PCIe link dropped or the device is offline. |

### Hang Classes and Recovery Ladder

1. **Missed IRQ (recoverable in-place)**: `toggle ^ prev` already has bit `seq` set. `aries_core_wait_done()` detects this immediately after timeout, completes the wait, and logs `recovered via toggle poll`. Inspect MSI/MSI-X allocation (`msi_vectors=1` fallback if interrupt remapping dropped vectors).
2. **Soft hang (recoverable on release/close)**: On `ARIES_IOC_UNLOCK_CORES` or FD close, `stop_and_quiesce_cores()` writes `0x02` (`STOP`) to the core (and all 4 local cores when `seq` is `0` or `5`), samples all 12 `CORE_DBG_DEP` counters (`DBG_CFG = 0x0` and `0x2`) across a `20 ms` interval up to two attempts, clears `CLUSTER_IRQ`, and issues a soft-reset pulse (`0x08 -> readback -> 1 us -> 0x00 -> readback`).
3. **Hard core wedging across module reload (requires PCI secondary-bus reset)**: An invalid instruction stream (such as a mismatched scoreboard `WAIT` mask, unaligned/corrupt relocation, or bad SRAM address) can wedge an internal DMA or MAC engine so that `0x02` / `0x08` soft-reset pulses do not clear `core_st`, and unloading/reloading `aries_open.ko` leaves the core stuck. Recover by unbinding the driver and triggering a PCI function or secondary-bus reset (`SBR`) on the upstream root port (only when the card is isolated on its downstream bus):

```sh
# 1. Stop all processes holding /dev/aries0 and unload the module
sudo modprobe -r aries_open

# 2. Confirm singleton reset scope and trigger PCI function reset (if supported)
BDF=0000:01:00.0
cat /sys/bus/pci/devices/$BDF/reset_method
echo 1 | sudo tee /sys/bus/pci/devices/$BDF/reset

# 3. If function reset does not recover, cycle Secondary Bus Reset (bit 6 of Bridge Control 0x3E)
#    on the card's dedicated upstream bridge <BRIDGE_BDF> (never on a shared bridge):
# sudo setpci -s <BRIDGE_BDF> BRIDGE_CONTROL=0040:0040
# sleep 0.1
# sudo setpci -s <BRIDGE_BDF> BRIDGE_CONTROL=0000:0040
# sleep 0.5
# echo 1 | sudo tee /sys/bus/pci/rescan

# 4. Reload driver and confirm clean ready log
sudo modprobe aries_open
dmesg | grep -E "aries_open|aries0" | tail -n 15
```

4. **DMA quarantine failure (requires cold power cycle)**: If `dmesg` prints `DMA ch<N> failed to quiesce ...; bus mastering disabled` followed on remove by `post-quarantine pci_reset_function_locked failed; quarantined mappings will be leaked` or `skipping DMA graveyard drain without verified PCI function reset`, leave the function unbound and perform a cold power cycle before reusing the host or card. Never assume reloading `aries_open.ko` clears an unconfirmed DMA quarantine (`source: this repository's source code aries_main.c, aries_pci.c`).

## Common Errno Reference

| Errno | Trigger in `aries_open.ko` | Resolution |
| --- | --- | --- |
| `-EACCES` | Write, `mmap`, or mutating ioctl on an `O_SYNC` monitor FD; or release/submit/wait on cores owned by another FD | Open `/dev/aries<N>` with `O_RDWR` (without `O_SYNC`) and lock cores on the same FD |
| `-EPERM` / open denied | User lacks `0660` group membership on `/dev/aries<N>` | Add user to the group configured in `60-aries-open.rules` (`render` by default) and re-login |
| `-EINVAL` | `byte_size == 0`, `byte_size > max_dma_bytes`, DMA targeting L2 SRAM (`0x1_0900_0000` / `0x1_1900_0000`), `mmap` without `VM_SHARED`, `mmap` targeting `SYS_REG`, negative `WAIT_DONE` timeout, or invalid core lock mask | Chunk transfers `<= 64 MiB`, respect L2 SRAM exclusion, use `MAP_SHARED` for BAR2/BAR4 |
| `-ENOMEM` | Exceeded `RLIMIT_MEMLOCK` (`ulimit -l`), per-FD `1 GiB` pin cap, global `max(RAM/4, 256 MiB)` pin cap, or no single 4 GiB DDR bank holds the requested span | Raise `ulimit -l` (or `/etc/security/limits.conf`), chunk DMA via `ARIES_DMA_CHUNK_BYTES`, or split `> 4 GiB` allocations across banks |
| `-EBUSY` | `POST_INFER` on a core already in `ARIES_CORE_RUNNING`, concurrent `DMA_TRANSACTION` on the same pinned context, or system suspend with open active FDs/VMAs | Wait for completion before resubmitting on the same core or DMA context |
| `-EIO` | `dma_dead` set after a previous channel failed to quiesce, or probe reset failed | Unbind/reload to trigger `pci_reset_function_locked`; if reset fails, cold power-cycle |
| `-ENODEV` | Device removing, PCI channel offline (`AER` / hotplug), or BAR MMIO read returned `0xFFFFFFFF` | Check `dmesg` for PCIe AER / link-down events and confirm PCIe slot seating |
| `-ETIMEDOUT` | Core `WAIT_DONE` or DMA poll/IRQ exceeded deadline | Inspect `dmesg` `wait_done timeout` or `DMA IRQ timeout` lines and apply the hang ladder above |

## Host Prerequisites Checklist

- IOMMU strict mode: confirm `/sys/bus/pci/devices/<BDF>/iommu_group/type` reads `DMA` and the group contains only the MLA100 function.
- Locked memory limit: `ulimit -l` must cover the runtime's `<= 64 MiB` staging buffer plus any persistent pre-pinned I/O pools (at least `256 MiB` recommended for large models).
- Secure Boot: if `modprobe aries_open` fails with `Key was rejected by service`, enroll your DKMS MOK key (`mokutil --import`) and rebuild with `mok_signing_key` / `mok_certificate` in `/etc/dkms/framework.conf`.
- Conflicting vendor module: only one driver can bind `0x209F:0x0000` at a time. Unload `aries` (official driver) before loading `aries_open`, and vice versa.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

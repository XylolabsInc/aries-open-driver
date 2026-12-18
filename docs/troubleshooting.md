# Driver troubleshooting and recovery

Diagnostics and recovery paths for `aries_open.ko` (`aries_core.c`, `aries_dma.c`, `aries_pci.c`, `aries_main.c`).

## Core hang classes and `core_st` diagnostics

When `ARIES_IOC_WAIT_DONE` expires without a toggle on `NPU_DONE_TOGGLE` (`0x0_1030_207C`), `log_wait_timeout_diag()` prints:

```text
wait_done timeout seq=<S> (cl<C> hc<H>): toggle=0x... prev=0x... istatus=0x... imask=0x... clk_top=0x... clk_sub=0x... cl_irq=[0x...,0x...] core_st=0x... core_ctl=0x...
```

### Reading the diagnostic fields

| Field | Healthy value while running/done | Fault indication |
| --- | --- | --- |
| `toggle` vs `prev` | Bit `seq` differs when done | Bit flipped: `aries_core_wait_done` recovers via toggle poll (`recovered via toggle poll (missed IRQ)`). Identical: core never signaled completion. |
| `clk_top`, `clk_sub` | `0x0`, `0x0` with open active FD or VMA | Non-zero (`0x1`/`0xC`): card remained clock-gated when work posted. |
| `cl_irq` | `0x0` when idle | Non-zero: latched cluster IRQ (cleared by `stop_and_quiesce_cores()` on release). |
| `core_st` | Core status at `0x0_1030_0000 + cl*0x1000 + hc*0x100` | Persistent non-idle across `STOP` (`0x02`) and soft-reset (`0x08 -> 0x00`): wedged core compute/DMA pipeline. |
| `core_ctl` | `0x00` (direct) or `0x80` (CQ) | `0xFFFFFFFF`: PCIe link dropped or device offline. |

### Hang classes and recovery ladder

1. Missed IRQ (recoverable in-place): `toggle ^ prev` already has bit `seq` set. `aries_core_wait_done()` detects this after timeout, completes the wait, and logs `recovered via toggle poll`. Inspect MSI/MSI-X allocation (`msi_vectors=1` fallback if interrupt remapping dropped vectors).
2. Soft hang (recoverable on release/close): on `ARIES_IOC_UNLOCK_CORES` or FD close, `stop_and_quiesce_cores()` writes `0x02` (`STOP`) to the core (and all 4 local cores when `seq` is `0` or `5`), samples all 12 `CORE_DBG_DEP` counters (`DBG_CFG = 0x0` and `0x2`) across `20 ms` (up to two attempts), clears `CLUSTER_IRQ`, and pulses soft-reset (`0x08 -> readback -> 1 us -> 0x00 -> readback`).
3. Hard core wedge across module reload (requires PCI secondary-bus reset): an invalid instruction stream (mismatched scoreboard `WAIT`, corrupt relocation, or bad SRAM address) can wedge a core DMA/MAC engine so `0x02`/`0x08` pulses do not clear `core_st` and reloading `aries_open.ko` leaves it stuck. Unload the driver and run a PCI function reset or dedicated-bridge Secondary Bus Reset (`SBR`):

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

4. DMA quarantine failure (requires cold power cycle): if `dmesg` prints `DMA ch<N> failed to quiesce ...; bus mastering disabled`, followed on remove by `post-quarantine pci_reset_function_locked failed; quarantined mappings will be leaked` or `skipping DMA graveyard drain without verified PCI function reset`, leave the device unbound and cold power-cycle the host. Reloading `aries_open.ko` does not clear unconfirmed DMA quarantine.

## Common errno reference

| Errno | Trigger in `aries_open.ko` | Resolution |
| --- | --- | --- |
| `-EACCES` | Write, `mmap`, or mutating ioctl on `O_SYNC` monitor FD; or release/submit/wait on cores owned by another FD | Open `/dev/aries<N>` with `O_RDWR` (without `O_SYNC`) and lock cores on the same FD |
| `-EPERM` / open denied | User lacks `0660` group membership on `/dev/aries<N>` | Add user to `60-aries-open.rules` group (`render` default) and re-login |
| `-EINVAL` | `byte_size == 0`, `byte_size > max_dma_bytes`, DMA targeting L2 SRAM (`0x1_0900_0000` / `0x1_1900_0000`), `mmap` without `VM_SHARED`, `mmap` targeting `SYS_REG`, negative `WAIT_DONE` timeout, or bad lock mask | Chunk transfers `<= 64 MiB`, avoid L2 SRAM, use `MAP_SHARED` for BAR2/BAR4 |
| `-ENOMEM` | Exceeded `RLIMIT_MEMLOCK` (`ulimit -l`), per-FD `1 GiB` pin cap, global `max(RAM/4, 256 MiB)` pin cap, or no single 4 GiB DDR bank fits the span | Raise `ulimit -l` (`/etc/security/limits.conf`), chunk via `ARIES_DMA_CHUNK_BYTES`, or split `> 4 GiB` across banks |
| `-EBUSY` | `POST_INFER` on `ARIES_CORE_RUNNING`, concurrent `DMA_TRANSACTION` on the same pinned ctx, or suspend with open FDs/VMAs | Wait for completion before resubmitting on the same core or DMA ctx |
| `-EIO` | `dma_dead` set after quiesce failure, or probe reset failed | Unbind/reload to trigger `pci_reset_function_locked`; if reset fails, cold power-cycle |
| `-ENODEV` | Removing, PCI channel offline (`AER` / hotplug), or BAR MMIO read returned `0xFFFFFFFF` | Check `dmesg` for PCIe AER / link-down and card seating |
| `-ETIMEDOUT` | Core `WAIT_DONE` or DMA poll/IRQ exceeded deadline | Inspect `dmesg` `wait_done timeout` or `DMA IRQ timeout` and apply the hang ladder |

## Host prerequisites checklist

- IOMMU strict mode: `/sys/bus/pci/devices/<BDF>/iommu_group/type` must read `DMA`, with only the MLA100 function in the group.
- Locked memory limit: `ulimit -l` must cover the `<= 64 MiB` staging buffer plus pre-pinned I/O pools (`>= 256 MiB` for large models).
- Secure Boot: if `modprobe aries_open` fails with `Key was rejected by service`, enroll the DKMS MOK key (`mokutil --import`) and set `mok_signing_key`/`mok_certificate` in `/etc/dkms/framework.conf`.
- Conflicting vendor module: only one driver binds `0x209F:0x0000` at a time; unload official `aries` before loading `aries_open`, and vice versa.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

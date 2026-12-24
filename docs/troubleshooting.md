<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# Troubleshooting

Installation problems are listed in [agent-quickstart.md](agent-quickstart.md#steps).

## A run doesn't finish

`ARIES_IOC_WAIT_DONE` returns `-ETIMEDOUT`, and `dmesg` shows a line like this:

```text
wait_done timeout seq=<S> (cl<C> hc<H>): toggle=0x... prev=0x... istatus=0x... imask=0x... clk_top=0x... clk_sub=0x... cl_irq=[0x...,0x...] core_st=0x... core_ctl=0x...
```

| Field | Meaning |
| --- | --- |
| `seq` | [Core number](device-interface.md#core-numbers) |
| `toggle`, `prev` | If bit `seq` is the same in both, the core has not finished |
| `clk_top`, `clk_sub` | Must be `0x0`. Otherwise the clocks were off. |
| `core_ctl` | `0xFFFFFFFF`: the PCIe link is down |

`recovered via toggle poll (missed IRQ)` means that the run finished but its interrupt got lost. If it appears often, load the module with `msi_vectors=1`.

## Recovery

Try these in order.

1. Close the program that holds the card. The driver then stops and resets its cores. If `dmesg` says `still active after STOP; forcing soft-reset`, do step 2 at once and don't use results from after that line: the core may still write to card memory that the next program gets.
2. If the next run times out too, unload the driver, reset the card and load the driver again:

   ```sh
   sudo fuser /dev/aries*          # must print nothing
   BDF=0000:01:00.0                # from lspci -d 209f:0000
   sudo modprobe -r aries_open &&
     echo 1 | sudo tee /sys/bus/pci/devices/$BDF/reset &&
     sleep 2 &&
     sudo modprobe aries_open
   sudo dmesg | grep -E "aries_open|aries0" | tail -n 15
   ```

   Don't reset the card while the driver is loaded; it doesn't notice the reset. The driver is loaded again only if the reset worked. If it failed, don't load the driver; go on with step 3.

3. Turn the host's power off and on if step 2 doesn't help. This is the only way out after `post-quarantine pci_reset_function_locked failed` or `skipping DMA graveyard drain without verified PCI function reset`; leave the driver unloaded until then.

## Error codes

| Error | Cause | Fix |
| --- | --- | --- |
| `EACCES` | The file is a monitor (`O_SYNC`), or another file holds the core. Without access to the node, `open` fails with it too. | Open with `O_RDWR` and lock the cores with the same file; add your user to the group `render` and log in again |
| `EINVAL` | Size 0 or above `max_dma_bytes`, a DMA address in a [refused range](memory-map-and-dma.md#bars), `mmap` without `MAP_SHARED`, or a wrong lock mask | Correct the call |
| `ENOMEM` | A [pinning limit](memory-map-and-dma.md#dma) is reached, or no 4 GiB bank has enough free space | Raise `ulimit -l`, use smaller transfers, or split the allocation |
| `EBUSY` | The core or DMA buffer is still in use, or the host tried to suspend with the card open | Wait for the run or transfer to end |
| `EIO` | DMA is in [quarantine](memory-map-and-dma.md#dma-quarantine) | See [Recovery](#recovery) from step 2 |
| `ENODEV` | The PCIe link is down or the card was removed | Look for PCIe errors in `dmesg`; check the seating |
| `ETIMEDOUT` | A run or transfer took too long | See [above](#a-run-doesnt-finish) |

## Host setup

Set the card's IOMMU group to the type `DMA` ([why](memory-map-and-dma.md#iommu)).

`ulimit -l` must cover the 64 MiB staging buffer and the model's I/O buffers. 256 MiB or more is a good value for large models.

If `modprobe` says `Key was rejected by service`, Secure Boot is on: set `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf` and enroll the key with `mokutil --import`.

Reload the driver after hibernation: v0.1.x has no code to restore the card then.

Only one driver can use the card. Unload Mobilint's `aries` before you load `aries_open`, and the other way round.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

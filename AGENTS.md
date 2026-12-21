<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

# AGENTS.md

Guide for automated agents working in `aries-open-driver`.

## Repository map

- `aries_main.c`, `aries_pci.c`, `aries_core.c`: module init, PCIe probe/remove, MSI/MSI-X, reset, and cluster/core dispatch.
- `aries_dma.c`, `aries_mm.c`: PLDA SG-DMA, `FAST_ABI v1` polled DMA, per-FD NPU DDR allocator, and DMA quarantine.
- `aries_cdev.c`, `aries_hwmon.c`, `uapi/`: `/dev/aries<N>` ioctl handlers, `hwmon` telemetry, and UAPI headers.
- `install.sh`, `Makefile`, `dkms.conf`, `60-aries-open.rules`: DKMS packaging and udev permissions (`MODE="0660", GROUP="render"`).
- `docs/`: [device-interface.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/device-interface.md), [memory-map-and-dma.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/memory-map-and-dma.md), [troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md).

## Standard commands

```sh
# Read-only status check (safe while jobs are running)
./install.sh --status

# Check the DKMS line of install.sh --status with stub dkms commands (no root, no card)
make test

# Compile check against current kernel headers (does not reload the module)
make KDIR="/lib/modules/$(uname -r)/build"

# Full DKMS build, install, udev reload, and modprobe (requires root and idle /dev/aries*)
sudo ./install.sh

# Clean uninstall
sudo ./install.sh --uninstall
```

## Operational rules

- Verify `fuser /dev/aries*` is empty before unloading or reinstalling `aries_open`.
- Keep userspace targets in `Makefile` inside `ifeq ($(KERNELRELEASE),)` so `kbuild` and `dkms build` stay clean.
- After modifying `uapi/` or ioctl structs, check compatibility with `aries-open-runtime/crates/aries-ioctl` and run `aries-rt selftest` on hardware or `--mock`.
- Check `dmesg | grep -i aries` after loading or testing; expect zero oops, warn, or unrecovered DMA faults.
- Keep commits signed (`git commit -S`) and update the `driver` submodule pointer in `aries-open-suite` right after pushing `main`.

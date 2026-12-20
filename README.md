<!-- SPDX-License-Identifier: GPL-2.0-only
     Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. -->

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/xylolabs-lockup-dark.svg">
    <img src="assets/xylolabs-lockup.svg" alt="Xylolabs" width="360">
  </picture>
</p>

<h1 align="center">aries-open-driver</h1>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--only-555555" alt="GPL-2.0-only license"></a>
  <img src="https://img.shields.io/badge/language-C-007ec6" alt="Language C">
  <a href="https://huggingface.co/collections/Xylolabs/mobilint-npu-6b21e5f45f42de7cebea5038"><img src="https://img.shields.io/badge/Hugging%20Face-collection-ffbf00" alt="Hugging Face collection"></a>
  <a href="https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/README.md"><img src="https://img.shields.io/badge/docs-read-007ec6" alt="Documentation"></a>
</p>

Linux PCIe driver (`aries_open.ko`) for the Mobilint ARIES (MLA100). Install via DKMS, install the udev rule, and load the module in one command:

```sh
git clone https://github.com/XylolabsInc/aries-open-driver.git && cd aries-open-driver
sudo ./install.sh
```

[Hugging Face collection](https://huggingface.co/collections/Xylolabs/mobilint-npu-6b21e5f45f42de7cebea5038) · [Xylolabs](https://xylolabs.com)

## Install and start

Requires Linux 5.15 through 7.0 kernel headers, `dkms`, and `make`. Stop any client holding `/dev/aries*` before reinstalling. On Secure Boot hosts, configure `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf`.

```sh
sudo ./install.sh                     # DKMS build, install, udev rule, and modprobe aries_open
./install.sh --status                 # check DKMS, loaded module, /dev/aries*, and hwmon
sudo usermod -aG render "$USER"       # grant non-root /dev/aries0 access (re-login to apply)
```

For an in-place module build without DKMS, run `make` (or `make KDIR=/lib/modules/<release>/build`). Remove the DKMS installation with `sudo ./install.sh --uninstall`.

## Capabilities

- `/dev/aries<N>` ioctl ABI (`ARIES_IOC_*`) for 2 clusters x 5 cores (2 global, 8 local), NPU DDR allocation, PLDA SG-DMA, and PMIC telemetry.
- `FAST_ABI v1`: polled DMA up to 64 KiB (`poll_dma_threshold`, `ARIES_OPEN_IOC_DMA_POLL`), batched CQ submission (`ARIES_OPEN_IOC_SUBMIT_BATCH`), and capability discovery (`ARIES_OPEN_IOC_FAST_INFO`).
- Up to 32 MSI/MSI-X vectors with fallback to single-vector MSI or legacy INTx, Linux `hwmon` (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`), and sysfs chip/core attributes.
- Per-FD DDR and pinned DMA tracking, DMA quarantine with post-quarantine PCI function reset (`pci_reset_function_locked`), hotplug guards (`pci_channel_offline`, `pci_device_is_present`), BAR `mmap` revocation, and PCIe error handlers.

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Max polled DMA transfer in bytes (`0` forces IRQ mode) |
| `msi_vectors` | `32` | Requested MSI/MSI-X vectors (`1..32`, falls back to `1`) |
| `max_dma_bytes` | `268435456` | Max single DMA alloc/transfer in bytes (default 256 MiB, hard cap 1 GiB) |

## Quickstart for Agents

Non-interactive check, build, and install sequence for coding and operations agents (see [AGENTS.md](AGENTS.md) for layout and safety rules):

```sh
# 1. Read-only health check (no root required)
./install.sh --status
fuser /dev/aries* 2>/dev/null || echo "idle"

# 2. Out-of-tree compile check without touching the running kernel module
make KDIR="/lib/modules/$(uname -r)/build"

# 3. Full DKMS install and load (only when no client holds /dev/aries*)
sudo ./install.sh
```

- Check `fuser /dev/aries*` before any `rmmod`, `modprobe`, or DKMS reinstall; `install.sh` aborts if a client holds the device.
- Never load both `aries_open` and the vendor `aries` module on the same PCI function simultaneously.
- Pair with [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) (`aries-rt info && aries-rt selftest`) to verify ioctl and DMA paths after install.

## License

`GPL-2.0-only` ([LICENSE](LICENSE), [NOTICE](NOTICE)). Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. Derived from Mobilint `aries-driver 1.15` (`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

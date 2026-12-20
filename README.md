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

The `aries_open` Linux driver connects a Mobilint ARIES (MLA100) card over PCIe.
Use Linux 5.15 through 7.0 with matching kernel headers, Git, Bash, a C toolchain,
GNU Make, DKMS, kmod, udev and psmisc (`fuser`). On Secure Boot hosts, set
`mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf` first.

## Install and start

Stop active clients before installing. DKMS builds the module, then the installer
sets the udev rule and loads `aries_open`. Check for the first card after loading.

```sh
git clone https://github.com/XylolabsInc/aries-open-driver.git && cd aries-open-driver &&
sudo ./install.sh &&
./install.sh --status && test -c /dev/aries0
```

For non-root access, run `sudo usermod -aG render "$USER"` and log in again.
Use `sudo ./install.sh --uninstall` to remove the driver.

[Hugging Face collection](https://huggingface.co/collections/Xylolabs/mobilint-npu-6b21e5f45f42de7cebea5038) · [Xylolabs](https://xylolabs.com)

## Quickstart for agents

From the checkout on Linux, build and inspect the module without root or a card.

```sh
make modules && test -s aries_open.ko && ./install.sh --status
```

Exit 0 means the build and status check passed. Stop on any other exit.
`--status` also exits 0 when no card is present. Use `test -c /dev/aries0`
to detect the first device node (0 present, 1 absent). The driver has no simulator.

Before reinstalling, check existing nodes with
[`sudo -n fuser /dev/aries*`](https://man7.org/linux/man-pages/man1/fuser.1.html).
Stop if you see PIDs or errors. On an idle card, `sudo -n ./install.sh` installs
and loads the driver without prompting. Unknown installer options exit 2.

Keep the vendor `aries` module off the
same PCI function. With [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime)
installed, `aries-rt info && aries-rt selftest` checks the live card.
See [AGENTS.md](AGENTS.md) for the source layout.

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

## License

`GPL-2.0-only` ([LICENSE](LICENSE), [NOTICE](NOTICE)). Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc. Derived from Mobilint `aries-driver 1.15` (`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

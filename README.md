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

`aries_open` is a Linux PCIe driver for the Mobilint ARIES NPU on the MLA100
card. It creates one `/dev/aries<N>` node per card, which
[aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) opens
to load and run models. It is derived from Mobilint's GPL `aries-driver` 1.15.

## Quickstart with agents

```sh
claude "Set up https://github.com/XylolabsInc/aries-open-driver by following its docs/agent-quickstart.md"
```

Codex and other coding agents take the same text.

## Slowstart for humans

You need an MLA100, Linux 5.15 to 7.0 and root. Stop every program that uses the card first. On Ubuntu or Debian:

```sh
sudo apt update && sudo apt install -y dkms git build-essential "linux-headers-$(uname -r)" kmod psmisc
git clone --branch v0.1.2 --depth 1 https://github.com/XylolabsInc/aries-open-driver.git
cd aries-open-driver
if lsmod | grep -qw aries; then sudo modprobe -r aries; fi   # unloads Mobilint's own driver if it is loaded
sudo ./install.sh
sudo usermod -aG render "$USER"   # use the card without root; log out and in again
./install.sh --status
cat /sys/module/aries_open/version
```

`--status` lists the module and a `/dev/aries0` node, and the last command prints:

```text
1.15.0-open2
```

DKMS rebuilds the module after each kernel update. Next, install [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) and run `aries-rt info`. If the module does not load, see [docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md): it covers Secure Boot, IOMMU and recovery.

## Installer options

| Option | Effect |
| --- | --- |
| `--status` | Print status only (no root needed) |
| `--no-load` | Install the DKMS module and udev rule without loading the module |
| `--kernel RELEASE` | Build for another installed kernel (default: `uname -r`) |
| `--uninstall` | Unload `aries_open`, remove the DKMS module and the udev rule |

## Module parameters

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `poll_dma_threshold` | `65536` | Largest DMA transfer, in bytes, that polls for completion instead of waiting for an interrupt (`0` always uses interrupts) |
| `msi_vectors` | `32` | MSI/MSI-X vectors to request (`1` to `32`; falls back to one vector) |
| `max_dma_bytes` | `268435456` | Largest single DMA allocation or transfer in bytes (256 MiB; capped at 1 GiB) |

## Documentation

- [docs/device-interface.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/device-interface.md): ioctls, sysfs
  attributes, `hwmon` channels and udev.
- [docs/memory-map-and-dma.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/memory-map-and-dma.md): BAR windows, DDR
  banks and the DMA engine.
- [docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md): core hangs, PCI reset
  and error codes.
- [aries-open-suite](https://github.com/XylolabsInc/aries-open-suite): the
  driver, runtime and compiler together, with measured results.

## License

`GPL-2.0-only` ([LICENSE](LICENSE), [NOTICE](NOTICE)). Copyright (c) 2026
Jiyong Youn (hletrd), Xylolabs Inc. Derived from Mobilint `aries-driver 1.15`
(`GPL-2.0-only`), Copyright (c) 2019- Mobilint Inc.

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

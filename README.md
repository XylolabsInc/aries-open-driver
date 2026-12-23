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

## Quickstart

`aries_open` is a kernel module, so it has to be built for the kernel you run.
DKMS builds it now and again after each kernel update.

```sh
git clone --branch v0.1.2 --depth 1 https://github.com/XylolabsInc/aries-open-driver.git
cd aries-open-driver
```

1. Install your kernel's headers, `dkms`, `make` and a C compiler. The build needs them; it does not need the card.
2. Unload Mobilint's `aries` module if it is loaded (`sudo modprobe -r aries`). Only one driver can bind the card.
3. Run `sudo ./install.sh`. It registers the source with DKMS, builds and installs the module, adds the udev rule and loads `aries_open`.
4. Add yourself to the `render` group and log in again, so you can open `/dev/aries0` without root.
5. Check with `./install.sh --status`, then install aries-open-runtime and run `aries-rt info`.

[docs/troubleshooting.md](https://github.com/XylolabsInc/aries-open-driver/blob/main/docs/troubleshooting.md) covers Secure Boot, IOMMU and
recovery; [AGENTS.md](AGENTS.md) maps the source files.

[docs/agent-quickstart.md](docs/agent-quickstart.md) has a prompt for coding agents, the host checks and the common failures.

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

# aries-open-driver

Linux PCIe kernel driver (`aries_open.ko`, GPL-2.0-only) for Mobilint ARIES / MLA100 accelerators (`0x209F:0x0000` and `0x1556:0x1111`), targeting Linux 5.15 through Linux 7.0.

## Features

- Full standard `/dev/aries<N>` ioctl ABI compatibility (`ARIES_IOC_*`) across 2 clusters x 5 cores (2 global cores + 8 local cores), NPU DDR allocation, PLDA scatter-gather DMA, and PMIC telemetry.
- `FAST_ABI v1` extensions: polled DMA fast path for transfers up to 64 KiB (`poll_dma_threshold` module parameter and `ARIES_OPEN_IOC_DMA_POLL`), batched command-queue submission (`ARIES_OPEN_IOC_SUBMIT_BATCH`), and capability discovery (`ARIES_OPEN_IOC_FAST_INFO`).
- Up to 32 MSI/MSI-X vectors with automatic fallback to single-vector MSI or legacy INTx.
- Standard Linux `hwmon` sensor interface (`temp1..4`, `in0..1`, `curr1..2`, `power1..2`, `pwm1`) alongside sysfs chip and core attributes.
- Per-file-descriptor NPU DDR and pinned DMA tracking with automatic teardown on process exit or crash.
- Surprise-removal and Thunderbolt hotplug safety via `pci_channel_offline` / `pci_device_is_present` guards and PCIe error handlers.

## Build

```sh
make
```

To build against a specific kernel tree:

```sh
make KDIR=/lib/modules/<kernel-release>/build
```

## DKMS & udev Installation

```sh
sudo cp -r . /usr/src/aries-open-driver-1.15.0
sudo dkms add -m aries-open-driver -v 1.15.0
sudo dkms build -m aries-open-driver -v 1.15.0
sudo dkms install -m aries-open-driver -v 1.15.0
sudo cp 60-aries-open.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

For Secure Boot hosts, configure `mok_signing_key` and `mok_certificate` in `/etc/dkms/framework.conf` before running `dkms build`.

## Module Parameters

| Parameter | Default | Description |
|---|---:|---|
| `poll_dma_threshold` | `65536` | Max DMA size in bytes using the polled fast path (`0` forces IRQ mode) |
| `msi_vectors` | `32` | Requested MSI/MSI-X vectors (`1..32`, falls back to `1` automatically) |

## License

`GPL-2.0-only`. See [LICENSE](LICENSE), [NOTICE](NOTICE), and [ORIGINS.md](ORIGINS.md).

Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver), Copyright (c) 2019- Mobilint Inc., GPL kernel module.

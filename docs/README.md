# aries-open-driver Engineering Documentation

Reference for `aries_open.ko`, the Linux PCIe kernel module for Mobilint ARIES (MLA100) NPUs (`GPL-2.0-only`).

## Documents

| Document | Scope |
| --- | --- |
| [memory-map-and-dma.md](memory-map-and-dma.md) | BAR0/BAR2/BAR4 windows, 4 x 4 GiB DDR banks, dual-RB allocator, PLDA 4-channel SG-DMA, 256 MiB cap, pin budgets, IOMMU `DMA`, BAR `mmap`, and quarantine/reset |
| [device-interface.md](device-interface.md) | `/dev/aries<N>` standard ioctls, `FAST_ABI v1` (`0x80..0x82`), core locking and CQ submission, sysfs, `hwmon`/PMIC decoders, module params, and udev |
| [troubleshooting.md](troubleshooting.md) | Hang classes (`core_st` diagnostics), PCI secondary-bus reset vs cold power cycle, DMA quarantine recovery, and errno triage |

## Stack Cross-Links

| Repository | Role | Engineering Docs |
| --- | --- | --- |
| [aries-open-suite](https://github.com/XylolabsInc/aries-open-suite) | Umbrella workspace, hardware architecture, validation, and results | [Suite docs index](https://github.com/XylolabsInc/aries-open-suite/blob/main/docs/README.md) |
| [aries-open-runtime](https://github.com/XylolabsInc/aries-open-runtime) | Pure-Rust `.mxq` v7/v8 runtime, core scheduler, `ImemTracker`, and LLM/VLM/ASR | [Runtime docs index](https://github.com/XylolabsInc/aries-open-runtime/blob/main/docs/README.md) |
| [aries-open-compiler](https://github.com/XylolabsInc/aries-open-compiler) | ONNX-to-MXQ compiler, 64-bit ISA, quantization, and 17-probe micro-suite | [Compiler docs index](https://github.com/XylolabsInc/aries-open-compiler/blob/main/docs/README.md) |

## Trademarks

Independent community project; not affiliated with, endorsed by, or sponsored by Mobilint, Inc. Mobilint and ARIES are trademarks or registered trademarks of Mobilint, Inc.

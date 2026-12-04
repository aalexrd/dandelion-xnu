# XNU on Xiaomi Redmi 10A (dandelion)

Experimental bring-up of Apple's open-source XNU kernel on the **Xiaomi Redmi 10A (`dandelion`)** (MediaTek MT6765, 8x Cortex-A53, GICv3, 3 GiB RAM).

This repository builds on [Cactarwin](https://github.com/austndoesui/Cactarwin) (Redmi 6A `cactus` Stage 79 baseline) and adds a clean **`DANDELION`** board target alongside `CACTUS` — covering the bare-metal boot shim, Android boot v2 packer, Linux MUSB CDC-ACM USB capture tooling, Apple Device Tree generator, XNU machine configuration patch (`0115-dandelion-machine-config.patch`), and GitHub Actions macOS build workflow.

**Status: bare-metal shim execution and MUSB CDC-ACM USB trace capture are proven on Redmi 10A hardware (`Stage 15 Early-4`); XNU kernel CI build for `DANDELION` is configured, and on-device XNU handoff is next. Full XNU boot / iOS userland has not been achieved.**

| Milestone | Status / Evidence |
| --- | --- |
| Stock LK → Android boot v2 (`tools/mkbootv2.py`) → shim | Proven on Redmi 10A (`dandelion`) |
| Raw MUSB USB CDC-ACM logging (`1209:0001`, Linux) | Proven: Stage 15 Early-4 captured `5,096` B (`91` CRC-valid CLOG frames, 0 bad/gaps/dups, session `0xca15e004`, `EL2`, `dbg_init` OK, `wdt_init` OK, live FDT `0x4545c` B) |
| Dandelion ADT (`tools/mkadt.py --dandelion`) | Implemented (`9,768` B ADT, collision-free `0x80000000..0xbfc00000` window) |
| XNU `DANDELION` patch (`0115-dandelion-machine-config.patch`) | Implemented & `git apply --check` verified on top of `0082`–`0114`; GitHub Actions build enabled |
| On-device EL2 → EL1 XNU handoff | Planned next (once CI kernel artifact is built) |
| Full XNU boot / on-screen console / iOS userland | **Not achieved** |

## Redmi 10A (`dandelion`) hardware map

Values confirmed from live device DTB and Stage 15 Early-4 hardware capture:

| Parameter | Value |
| --- | --- |
| SoC | MediaTek MT6765 (8x ARM Cortex-A53, ARMv8.0) |
| Interrupt controller | GICv3 @ `0x0c000000` (`CACTUS_GICR_PIDR2=0xffe8`, `SWEET_IPI_SGI=8`) |
| Physical RAM | `0x40000000..0x100000000` (3 GiB) |
| XNU contiguous RAM window (`mkadt.py --dandelion`) | `0x80000000..0xbfc00000` (`0x3fc00000` B / 1020 MiB — avoids `tee-log`, `atf-log`, `atf-ramdump` at `0xbfc00000..0xbfffffff` and `dramc-rk0` at `0xfffff000`) |
| Framebuffer | `0x7ec50000..0x7fbfffff` (`720x1600`, 32 bpp, stride `2880`) |
| Pstore (`ramoops`) | `0x47c90000` (`0xe0000` B) |

## Repository layout

| Path | Purpose |
| --- | --- |
| [shim/](shim/) | Bare-metal EL2/EL1 shim (`board.h`, `build.sh`), Linux USB CDC-ACM receiver (`watch-usb-linux.py`), CLOG trace decoder (`decode-cactus-usb.py`), and host checks |
| [tools/](tools/) | Android boot v1/v2 image packer (`mkbootv2.py`), ADT generator (`mkadt.py --dandelion`), payload packer (`mkpayload.py`), and QEMU helper (`qemu-sweet.py --dandelion`) |
| [xnu/patches/](xnu/patches/) | Ordered XNU patch series: inherited `0001`–`0081`, Cactus `0082`–`0114`, and Dandelion `0115-dandelion-machine-config.patch` |
| [.github/workflows/xnu.yml](.github/workflows/xnu.yml) | macOS (`macos-15-intel`) GitHub Actions workflow to build `xnu-8796` for `DANDELION`, `CACTUS`, or `SWEET` |
| [xnu/README.md](xnu/README.md) | Inherited Cactus XNU configuration and build background |
| [NOTES.md](NOTES.md) | Upstream Cactus Stage 79 engineering notes |

## Building XNU on GitHub Actions

The workflow defaults to `SWEET`, so pass `machine_config=DANDELION` explicitly when dispatching a build:

```sh
gh workflow run xnu.yml --ref main -f machine_config=DANDELION -f kernel_config=DEVELOPMENT
```

The workflow runs on `macos-15-intel`, builds `xnu-8796` (macOS 13.5 via `darwin-xnu-build`), verifies patches `0100`–`0115`, and compiles `libfirehose_kernel` with `-mcpu=cortex-a53 -mno-outline-atomics`.

## Local shim build & Linux USB capture

### Prerequisites

- Linux host with `aarch64-linux-gnu-gcc`, `aarch64-linux-gnu-objcopy`, Python 3, and `fastboot`
- Stock Redmi 10A `boot.bin` placed at `../backup/boot.bin` (outside Git) so `shim/build.sh` can extract the base FDT automatically
- udev rule granting non-root access to USB VID `1209`, PID `0001` (or membership in the `dialout` group)

### Build the shim

Diagnostic image (`shim/out/dandelion/shim-diag-boot.img`):

```sh
cd shim
BOARD=dandelion ./build.sh
```

Stage 15 Early-4 USB capture probe:

```sh
cd shim
BOARD=dandelion STAGE15=1 STAGE15_EARLY=4 TAG=stage15-early4 ./build.sh
```

Generate the Dandelion Apple Device Tree:

```sh
python3 tools/mkadt.py /tmp/dandelion.adt --dandelion
```

### Capture and decode USB logs on Linux

Start the CDC-ACM receiver **before** rebooting the phone (listens for USB VID `1209`, PID `0001` on `/dev/ttyACM*`, asserts DTR/RTS, saves `session-*.bin`, and automatically decodes frames):

```sh
python3 shim/watch-usb-linux.py --seconds 120
```

To decode a saved capture manually:

```sh
python3 shim/decode-cactus-usb.py path/to/session.bin --show 90
```

## Hardware testing warnings

- Verify `fastboot getvar product` reports `dandelion` (or `blossom` in recovery) and always keep a verified backup of your stock `boot` partition outside Git.
- On Redmi 10A (`dandelion`), as on Redmi 6A (`cactus`), `fastboot boot IMAGE` boots the **installed** `boot` partition instead of the downloaded image. Proven hardware tests flash the boot partition directly (`fastboot flash boot IMAGE && fastboot reboot`) and restore stock `boot.bin` afterward.
- Compiled kernels, firmware dumps, stock partition backups, device serials, and raw USB traces are **not** committed to Git.

## Lineage & scope

This repository is forked from [Cactarwin](https://github.com/austndoesui/Cactarwin) (`stage61-cactus-gicr-id-guard`), which itself descends from `ios-sweet`. Legacy `sweet` and `cactus` names remain in numbered patches and helper scripts to preserve build ordering and compatibility with upstream; they do not imply compatibility beyond what is tested above.

This is experimental kernel/platform research. The Redmi 10A currently has **no bootable iOS GUI, complete XNU startup, on-screen diagnostic console, or working iOS radio/storage stack**.

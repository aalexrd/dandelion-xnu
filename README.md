# XNU on Xiaomi Redmi 10A (dandelion)

Experimental bring-up of Apple's open-source XNU kernel on the **Xiaomi Redmi 10A (`dandelion`)** (MediaTek MT6765, 8x Cortex-A53, GICv3, 3 GiB RAM).

This repository builds on [Cactarwin](https://github.com/austndoesui/Cactarwin) (Redmi 6A `cactus` Stage 79 baseline) and adds a clean **`DANDELION`** board target alongside `CACTUS` — covering the bare-metal boot shim, Android boot v2 packer, Linux MUSB CDC-ACM USB capture tooling, Apple Device Tree generator, XNU machine configuration patch (`0115-dandelion-machine-config.patch`), and GitHub Actions macOS build workflow.

**Status: Apple's XNU kernel (`xnu-8796`, `DANDELION` `DEVELOPMENT`) boots on the Xiaomi Redmi 10A (`dandelion`) with a crisp on-screen framebuffer console, `mockfs` root (`md0`), and ARM64 EL0 userland PID 1 (`/sbin/launchd`) executing verified syscalls (`getpid()` green status bar). Full iOS userland (SpringBoard / HFS+ eMMC rootfs / touch) is not achieved yet.**

| Milestone | Status / Evidence |
| --- | --- |
| Stock LK → Android boot v2 (`tools/mkbootv2.py`) → shim | Proven on Redmi 10A (`dandelion`) |
| Raw MUSB USB CDC-ACM logging (`1209:0001`, Linux) | Proven: Stage 15 Early-4 (`91` frames) + full XNU handoff capture (`22`–`23` CRC-valid CLOG frames, 0 bad/gaps/dups, `0x1500`→`0x1508`) |
| XNU `DANDELION` `DEVELOPMENT` CI build (`0115-dandelion-machine-config.patch`) | Proven: `kernel.development.dandelion` built cleanly on `macos-15-intel` |
| On-device EL2 → EL1 XNU handoff & live framebuffer console | Proven: `S15_EL1_READY` (`0x1507`) & `S15_XNU_BRANCH` (`0x1508`) at `EL1`; live `DISP_OVL0` Layer 0 (`0x7ec50000`, pitch `0xb80` = `2944`) displays readable XNU boot logs |
| ARM64 EL0 userland PID 1 (`/sbin/launchd` on `rd=md0`, `cpus=1`) | Proven: green `PID1 RUNNING - user syscall verified` bar, `STATUS: ST68 PID1 exec returned`, `SWEET HFS` & `SWEET Sandbox` registered |
| SMP (`cpus=8`), MT6765 MSDC eMMC block driver, full iOS userland & touch | **Planned next** |

## Redmi 10A (`dandelion`) hardware map

Values confirmed from live device DTB, Stage 15 hardware captures, and live `DISP_OVL0` (`0x1400b000`) register snapshots:

| Parameter | Value |
| --- | --- |
| SoC | MediaTek MT6765 (8x ARM Cortex-A53, ARMv8.0) |
| Interrupt controller | GICv3 @ `0x0c000000` (`CACTUS_GICR_PIDR2=0xffe8`, `SWEET_IPI_SGI=8`) |
| Physical RAM | `0x40000000..0x100000000` (3 GiB) |
| XNU contiguous RAM window (`mkadt.py --dandelion`) | `0xd0000000..0xffc00000` (`0x2fc00000` B / 764 MiB — above all 19 boot-mode LK static + dynamic `reserved-memory` pools and below `dramc-rk0` at `0xfffff000`) |
| Live LK framebuffer (`DISP_OVL0` L0) | `0x7ec50000` (`720x1600`, 32 bpp `CLRFMT=2`, hardware `L0_PITCH=0xb80` = `2944` bytes / `736 × 4`) |
| Pstore (`ramoops`) | `0x47c90000` (`0xe0000` B) |
| Storage (for future full iOS rootfs) | MediaTek MSDC0 eMMC (`11230000.mmc`) |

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

The workflow defaults to `DANDELION` (`DEVELOPMENT`), and also supports `CACTUS` and `SWEET`:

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

Build the minimal PID 1 (`sweet-init`), Dandelion ADT, `SWEETXNU` payload, and bootable XNU image (given a downloaded `kernel.development.dandelion` from GitHub Actions):

```sh
clang -target arm64-apple-ios16.0 -c tools/sweet-init.S -o shim/out/dandelion/sweet-init.o
python3 tools/mkinit.py shim/out/dandelion/sweet-init.o shim/out/dandelion/sweet-init
python3 tools/mkadt.py shim/out/dandelion/dandelion.adt --dandelion
python3 tools/mkpayload.py path/to/kernel.development.dandelion \
  shim/out/dandelion/dandelion.adt shim/out/dandelion/payload.bin \
  --ramdisk shim/out/dandelion/sweet-init \
  --cmdline "debug=0x14e serial=3 -v keepsyms=1 rd=md0 cpus=1"
cd shim && BOARD=dandelion STAGE15=1 TAG=xnu-pid1 ./build.sh out/dandelion/payload.bin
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

This is experimental kernel/platform research. While XNU boots to an on-screen console and runs a minimal EL0 userland PID 1 (`mockfs` RAMDisk), the Redmi 10A does **not** yet have a bootable iOS GUI (SpringBoard), MSDC eMMC storage driver, touch input, or radio/Wi-Fi stack.

# Repository guidance: Redmi 6A / cactus XNU

This repository is **Cactus (MediaTek MT6761/MT6765)**. Read [README.md](README.md), [NOTES.md](NOTES.md), and the relevant `shim/TRACE-STAGE*.md` before changing boot code. For older experiments, see [docs/CACTUS-BRINGUP-HISTORY.md](docs/CACTUS-BRINGUP-HISTORY.md). `../issue.txt` is an older handoff; current hardware evidence in `NOTES.md` takes precedence.

## Dandelion (Redmi 10A, MT6765) — active work

This fork (`aalexrd/dandelion-xnu`) now targets **dandelion**; the cactus guidance below is retained history and partly differs (dandelion is flashed and checked on screen, not over COM25).

**Verified state (2026-12-04, on hardware):** banner kernel boots with `cpus=1 rd=md0` to "PID1 RUNNING – user syscall verified", CPU 1/1 initialised, root on the embedded ramdisk `md0`. Console banner, curved-screen margins and status bar (720x1600, stride 2944) display correctly.

**Next blocker:** no persistent root filesystem. Patch `0117-dandelion-msdc-root-device.patch` adds a read-only eMMC (MSDC0 @ `0x11230000`) driver: `msdcprobe=1` dumps host registers + GPT without registering anything; `rd=msdcroot0` (partition chosen by `msdcroot=`, default `userdata`) roots on it. Register offsets come from Linux `mtk-sd`, not MT6765 docs; polled CMD17 PIO may fail if LK left the host in DMA/HS400. **Probe PASS on hardware (commit `c5840cc`, `msdcprobe=1`):** polled CMD17 PIO reads work with the host state LK leaves. Registers: `CFG 0x2200199 PS 0x81ff0002 SDC_CFG 0x9020000 STS 0 INT 0 FIFOCS 0`. GPT parsed with 41 entries (sector units, 512 B): `boot_para` 0x40, `recovery` 0x840 (64 MiB), `boot` 0x2b9400 (64 MiB), `super` 0x2e8000 (4600 MiB), `vbmeta` 0xbe8000, `cache` 0xbec000 (432 MiB), `userdata` 0xcc4000 (53044 MiB). userdata is Android (ext4/f2fs, likely encrypted), so XNU cannot root on it as is. A root filesystem image has to be written to a partition first.

**Console rules (learned on hardware):**
- `kprintf` goes to serial only. Anything that must be seen on the phone must use `printf` (BSD) or `IOLog` (IOKit).
- `fbcon_stage53_progress()` (status bar) does nothing once the console has wrapped, and later stages overwrite it. Don't rely on it for results reported after early boot.
- `debug_log_init: Error!! gPanicBase is still not initialized` appears on every boot and is not the blocker.

**Build and flash loop:**
1. Push to `main`. CI (`.github/workflows/xnu.yml`, about 8 min) produces the `xnu-kernel` artifact with `SHA256SUMS`. A new push cancels a run in progress.
2. `gh run download <id> -n xnu-kernel -D ../artifacts/run-<id>`, then `sha256sum -c SHA256SUMS`.
3. `python3 tools/mkadt.py shim/out/dandelion/dandelion.adt --dandelion`. The missing `d22ap.adt` warning is expected.
4. `python3 tools/mkpayload.py <kernel> shim/out/dandelion/dandelion.adt shim/out/dandelion/payload.bin --ramdisk shim/out/dandelion/sweet-init --cmdline "debug=0x14e serial=3 -v keepsyms=1 rd=md0 cpus=1 [extra args]"`
5. `cd shim && BOARD=dandelion STAGE15=1 TAG=<name> ./build.sh out/dandelion/payload.bin`
6. Check that `fastboot getvar product` reports `dandelion`, then `fastboot flash boot shim/out/dandelion/shim-<name>-boot.img` and `fastboot reboot`. The "Failed to fetch … super partition" warning is harmless. The user reports results as photos of the screen.

**History:** earlier Antigravity CLI sessions are stored in `~/.gemini/antigravity-cli/conversations/5b711755-….db` (SQLite `steps` table, protobuf payloads; step_type 14 = user, 15 = agent).

## Verified hardware constraints

- Stock LK loads Android **boot image header v2**; the diagnostic shim can call into embedded XNU via EL2 → EL1.
- Cactus uses **4 KiB hardware translation pages**, while the experimental XNU port uses **16 KiB software VM pages**. Do not import another device's memory assumptions.
- Raw binary diagnostics are transmitted over MUSB CDC, USB VID 1209 / PID 0001 (Windows COM port varies). Keep the event stream and strict host decoder together.
- The Stage 25/build 30 capture proves a zero L1 descriptor at VA `0xfffffff04a000000` while mapping the framebuffer. The next XNU source fix should correctly reserve/allocate early pmap tables in `arm_vm_init.c`. No Stage 26 image has been validated yet.
- LK leaves the MI logo visible during logging. Memory readback of a modified framebuffer does **not** prove visible scanout or a functioning XNU console.

## Working conventions

- Use host-side, locally reproducible tests and WSL builds for diagnostic shims. The XNU CI configuration must explicitly select `CACTUS`; the inherited workflow's default can still be `SWEET`.
- Before a hardware trial: verify `fastboot getvar product` is `cactus`, image header and hash, and start the independent COM25 watcher. The user maintains their own existing boot/recovery rollback images; **do not redo backups**.
- `fastboot boot IMAGE` has not reliably loaded the supplied temporary image on cactus. Actual authorized trials flash the boot partition. `fastboot oem reboot-recovery` can enter TWRP from fastboot.
- Preserve unrelated changes and ignored device artifacts. Never commit generated `shim/out/` content, hardware dumps, serial numbers, device calibration or private account information.
- Record a test as **PASS** only with hardware or local verification appropriate to that claim. Distinguish compiled, flashed, logged, and fully booted states. Document the next blocker and its primary evidence.
- The shim/XNU source inherited numbered patch names and some shared tooling from an older project. Do not rename, remove or indiscriminately apply those code patches solely because filenames contain `sweet`. They must be audited for Cactus hardware assumptions.
- Keep [NOTES.md](NOTES.md) brief and current; put extensive stage experiments into `shim/TRACE-STAGE*.md` or the history archive. Update these documents when a milestone changes.

## Current next task

**Dandelion:** eMMC read path verified. Next: choose a partition for an HFS root image (candidate: `cache`, 432 MiB, after confirming backups), flash the image there, and boot `rd=msdcroot0 msdcroot=<name>` (read-only root).

Cactus (paused): Stage 26: fix actual XNU early page-table allocation for framebuffer `io_map()` using the observed Stage 25 VA/PA range; rebuild the XNU payload and diagnostic shim, retain COM25 first-exception telemetry, test that the previous `pmap_map_bd` panic is passed, then independently validate visible scanout.

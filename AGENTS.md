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

**Root filesystem images (eMMC root):**
- No ramdisk: build the payload without `--ramdisk` and boot with `rd=msdcroot0 msdcroot=<partition>`. The kernel execs `/sbin/launchd` from the mounted root. The kernel has HFS+ (`hfs-627.100.6`), and the driver is read-only.
- **Test root (`cache`, wiped 2026-12-04):** a 64 MiB case-sensitive HFS+ image holding `sweet-init` as `/sbin/launchd`. It was made without sudo: Ubuntu's `mkfs.hfsplus` (from `apt-get download hfsprogs` + `dpkg -x`), filled through `udisksctl loop-setup` + `udisksctl mount`. Boot result not yet recorded.
- **iOS root (`userdata`, wiped 2026-12-04):** IPSW `iPhone10,3,iPhone10,6_16.7.16_20H392` (d22ap). OS = `087-86698-044.dmg` (UDIF, LZFSE), SystemOS = `087-86593-047.dmg`, AppOS = `087-86715-047.dmg` (raw APFS). Build with `tools/mkiosroot.sh OS SystemOS AppOS ios-root.img 16G`. It needs `apfs-fuse` and the user's sudo, so the user runs it. The userspace (16.7.16) is newer than the kernel (xnu-8796 = 16.4).
- **Read-only root boot (2026-12-04, kernel from run 47295790386):** the driver found `userdata`, `BSD root: msdcroot0, major 1, minor 0`, and HFS+ read the volume from eMMC (journal at `joffset 0x82000`). The mount then fails: XNU must **initialize the empty journal** that Linux `mkfs.hfsplus -J` leaves, even for a read-only root. `jnl: do_jnl_io: strategy err 0x1e` (EROFS from the driver) → `hfs_mountfs error=22` → `cannot mount root, errno = 19`, and the kernel retries the mount forever. So a journaled root needs write support. Write support (CMD24 PIO, `msdcwrite=1`, only `userdata`/`cache`, bounds-checked) is commit `cb83a8d`, not yet tested on hardware.
- **Read-write root boot PASS (2026-12-04, `cb83a8d`, `msdcwrite=1`):** `"userdata" … READ-WRITE`, HFS journal initialized, `hfs: mounted iOSRoot on device b(1, 0)` (`root volume is not authenticated (error 25); continuing unsealed`), and Apple `/sbin/launchd` exec'd (status ST75 PID1 image activated). Then panic `unexpected SIGKILL of launchd (CS_KILLED) … namespace 9 code 0xe` = EXEC_EXIT_REASON_WRONG_PLATFORM. The kernel is a macOS-target XNU, so iOS binaries count as a foreign platform; boot-arg `unentitled_ios_sim_launch=1` allows them.
- **Sweet-port history is in git** (`git show 5e7f56b:NOTES.md`): that port already got Apple launchd, its daemons, SpringBoard and backboardd running (display was the wall). Its last cmdline: `rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 ufsrw=1 rootrw=1 launchd_unsecure_cache=1 wdt=-1` (+ `wdt_test=no_user_checkin`, `sweetfb_*`). DANDELION builds also define `ARM64_BOARD_CONFIG_SWEET` and `_CACTUS` (patch 0115), so sweet-guarded patches such as `rootrw` (0031) and the watchdog are active. Check the sweet notes before debugging any iOS userspace failure.
- **libignition PASS, shared cache refused (2026-12-04):** with the sweet cmdline launchd runs (`Darwin Ignition Sequence`, `ignition sequence complete`, finds `/System/Library/Caches/com.apple.dyld`). Then `disallowing unsupported code signature page shift: 14` / `unable to create a validated cs_blob object: 85` / `Library not loaded: /usr/lib/libSystem.B.dylib` → panic. Cause: A53 has no 16 KiB granule, so this kernel's PAGE_SHIFT is 12, while the iOS shared cache uses 16 KiB hash pages. Patch **0118** (`bsd/kern/ubc_subr.c`, DANDELION only) accepts page shift 14 and trusts pages under such hashes (bring-up, logged once as `DANDELION CS: trusting …`). Built in CI run 47357235226 → `shim-xnu-ios-0118-boot.img`.
- **launchd PASS, boot task blocked (2026-12-04, 0118 + sweet-root-tweaks image):** the shared cache maps (only `not in trust cache` warnings, as on sweet), `Darwin Bootstrapper Version 7.0.0`, `entering ondemand mode`, `Doing boot task`. Then `mount-phase-1 - posix_spawn: 14: Bad address` → userspace panic. Cause: cactus patch 0112 makes `exec_save_path` return EFAULT for any path outside init's bootstrap scratch page while `cactus_init_shadow_ready` is set, and nothing ever cleared it. Patch **0119** (DANDELION) clears it once init's first execve succeeds (verified to apply after 0042/0103/0106/0108–0113 on xnu-8796.141.3 `kern_exec.c`). The cactus PID1 patches 0106–0114 are bring-up hacks: suspect them first for any later exec or copyin oddity.
- **Boot tasks PASS, TCP panic (2026-12-04, 0119):** launchd ran finish-restore, finish-demo-restore, sysstatuscheck, prng_seedctl, launchd_cache_loader (`Cache sent to launchd successfully`). Then a kernel data abort at `tcp_newtcpcb+0xf0`, far 0x18: `tcp_cc_algo_list[]` was empty. Cactus **0105** (minimal PID1) skips, under `CACTUS`, skywalk_init, the NETWORKING init blocks (necp, netagent, cfil, utun, netsrc, nstat, `tcp_cc_init`, `net_init_run`), loopattach (no lo0), gif, pflog and ether_family_init. Patch **0120** re-enables them all for DANDELION. Symbolize panics with `llvm-nm-18 -n` on the CI kernel (slide 0).
- **Commit audit (2026-12-04):** every branch of `origin` and `upstream` (austndoesui/Cactarwin, last activity 2026-11-07) is already in our history; all sweet patches 0001–0081 are applied. Not yet applied: `tools/sweet-root-tweaks.py`, which turned sweet's mkiosroot output into images that reach the home screen (launchd `_PanicOnCrash` off, CommCenter removed, containers, Setup skipped, activation, …). It needs sudo on the mounted HFS image, then a re-flash of `userdata`.
- **Other XNU-on-Android ports (checked 2026-12-04):**
  - `oosexgang/hakios-xnu-kernel` (HackiOS, XNU 8796.121.2 + unmodified iOS 16.5 to the home screen). Branch **`mtk`** = Infinix Hot 20 (Helio G85, MT6769): `docs/mtk-porting.md` (12-step MTK bring-up), `docs/x6826b-emmc.md`, `bsd/dev/redwood_emmc.c` (MSDC0 0x11230000 PIO, CMD17/CMD18+CMD12, read-only; system volume APFS on eMMC, small root on md0, `rd=md0 emmc_root=1`), MediaTek touch, keys, battery, Mali, BT, camera drivers, and an iOS-target (`config_embedded`) kernel with its own miniamfi that enforces no code signing. Its CPUs support 16 KiB pages, so it never needed our 0118.
  - `dipa-studio/ios-sweet` (our ancestor): only new item is `mkadt: emit a panic log region (/pram + embedded-panic-log-size)` (1664d63).
  - `edi194/ios-fajita` (OnePlus 6T, sweet-based, reached SpringBoard): generic items worth taking: block-level root-image updates (no 12 GB re-flash), persistent panic log ring (0094), empty IOAcceleratorES (0087, 30 s faster backboardd), a second partition region as the data volume, and 'SpringBoard blocker is the D22 identity'.
- **Power off from fastboot:** `fastboot oem poweroff`.
- **Flashing large images:** max-download-size is 128 MiB. Flashing a 16 GiB **raw** image makes host `fastboot` abort with `std::bad_alloc` before it sends anything. Always convert first: `python3 tools/img2simg.py raw.img out.simg` (all-zero blocks become DONT_CARE; 16 GiB → 11.3 GiB), then `fastboot flash userdata out.simg`.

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

**Dandelion:** flash `shim/out/dandelion/shim-xnu-ios-launchd-boot.img` (kernel `cb83a8d`, cmdline `rd=msdcroot0 msdcroot=userdata msdcwrite=1 rootrw=1 unentitled_ios_sim_launch=1 ignition_level=1 launchd_unsecure_cache=1 wdt=-1 cpus=1`) and see how far Apple launchd gets. Expect the failures the sweet port hit, in order (fsck platform-binary check → 0036 already applied; watchdogd; cryptexd crypto-hash-method; display/backboardd).

Cactus (paused): Stage 26: fix actual XNU early page-table allocation for framebuffer `io_map()` using the observed Stage 25 VA/PA range; rebuild the XNU payload and diagnostic shim, retain COM25 first-exception telemetry, test that the previous `pmap_map_bd` panic is passed, then independently validate visible scanout.

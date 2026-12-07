#!/usr/bin/env python3
"""Build the minimal Apple Device Tree that the SWEET xnu needs to boot.

Only what the early boot path actually reads (see NOTES.md); every MMIO
address comes from the sweet live FDT. Usage:  mkadt.py OUT.adt [--dump] [--qemu] [--highmem] [--cactus] [--dandelion]
"""
import hashlib, os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import adt  # noqa: E402

# Kernel-managed RAM: above every Qualcomm XPU carve-out (see NOTES.md)
PHYS_BASE = 0xb0000000
MEM_SIZE = 0x4d000000
# --highmem (phone only): the whole upper DDR bank. The live FDT memory node is
# <0x80000000 2G>, <0x1_00000000 0xfcc00000>; every fixed reserved-memory
# carve-out is in the low bank and the dynamic pools are limited below 4G.
HIGH_PHYS_BASE = 0x100000000
HIGH_MEM_SIZE = 0xfcc00000
# /arm-io children are relative to this; it must not be 0 (serial_init bails)
SOC_BASE = 0x01000000

GICD, GICD_SIZE = 0x17a00000, 0x10000
GICR, GICR_SIZE = 0x17a60000, 0x100000
FB, FB_SIZE = 0x9c000000, 0x1700000
SWEET_ECID = 0x5357454554000001  # 'SWEET' + 1, synthetic
FB_W, FB_H, FB_STRIDE = 1080, 2400, 1080 * 4
# Internal UFS host (ufshc@1d84000 "ufs_mem"); QEMU virt has none
UFS, UFS_SIZE = 0x01d84000, 0x3000
TIMEBASE = 19200000
VTIMER_INTID = 19
# QEMU virt (-M virt,gic-version=3 -cpu cortex-a76): GICD/GICR and the generic timer's CNTFRQ
QEMU_GICD, QEMU_GICR, QEMU_TIMEBASE = 0x08000000, 0x080a0000, 62500000
QEMU_VTIMER_INTID = 27

# Redmi 6A (cactus, MediaTek MT6765): 2GB at 0x40000000..0xc0000000. The
# kernel-managed range starts above the live framebuffer (0x5e605000) and
# ends at the top of RAM; >1GB makes XNU use 16K software pages on a 4K
# hardware granule. GIC and CNTFRQ come from the live FDT.
CACTUS_PHYS_BASE = 0x70000000
CACTUS_MEM_SIZE = 0x50000000
CACTUS_GICD, CACTUS_GICD_SIZE = 0x0c000000, 0x40000
CACTUS_GICR, CACTUS_GICR_SIZE = 0x0c100000, 0x200000
CACTUS_FB, CACTUS_FB_SIZE = 0x5e605000, 0x17bb000
CACTUS_FB_W, CACTUS_FB_H, CACTUS_FB_STRIDE = 720, 1440, 720 * 4
CACTUS_TIMEBASE = 13000000
CACTUS_VTIMER_INTID = 27

# Redmi 10A (dandelion, MediaTek MT6765): 3GB at 0x40000000..0x100000000.
# Boot-mode LK allocates dynamic reserved-memory pools (scp_share, soter,
# sspm_share, consys, wifi, ion-carveout) below 0xd0000000, and dramc-rk0
# sits at 0xfffff000..0x100000000. Use 0xd0000000..0xffc00000 (764 MiB),
# 4 MiB-aligned and free of both static mblocks and dynamic alloc-ranges.
DANDELION_PHYS_BASE = 0xd0000000
DANDELION_MEM_SIZE = 0x2fc00000
DANDELION_GICD, DANDELION_GICD_SIZE = 0x0c000000, 0x40000
DANDELION_GICR, DANDELION_GICR_SIZE = 0x0c100000, 0x200000
DANDELION_FB, DANDELION_FB_SIZE = 0x7ec50000, 0xfb0000
DANDELION_FB_W, DANDELION_FB_H, DANDELION_FB_STRIDE = 720, 1600, 2944
DANDELION_MSDC0, DANDELION_MSDC0_SIZE = 0x11230000, 0x10000
DANDELION_TIMEBASE = 13000000
DANDELION_VTIMER_INTID = 27

BOOT_MANIFEST_HASH = hashlib.sha384(b'sweet boot manifest').digest()

# The iOS userland is the iPhone X (iPhone10,3 / D22AP) IPSW. MobileGestalt
# derives product type, device class, home-button-less UI, artwork etc. from
# the root identity and /product of the real D22AP device tree. That tree is
# an Apple artifact (kept out of git): extract it from the IPSW with
#   tools/remotezip.py URL DeviceTree.d22ap.im4p DIR
#   ipsw img4 im4p extract DIR/Firmware/all_flash/DeviceTree.d22ap.im4p -o d22ap.adt
D22AP_ADT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../research/ipsw-x/d22ap.adt')


def d22ap_product(path=D22AP_ADT):
    """/product properties of the real D22AP tree, without the syscfg
    placeholders iBoot would fill in (flag bit set) and the node bookkeeping."""
    if not os.path.exists(path):
        print(f'warning: {path} missing, no /product node', file=sys.stderr)
        return None
    root, _ = adt.parse(open(path, 'rb').read())
    for c in root.children:
        if dict((k, v) for k, f, v in c.props).get('name') == b'product\0':
            return [(k, v) for k, f, v in c.props if not f and k not in ('name', 'AAPL,phandle')]
    raise SystemExit(f'{path}: no /product node')

u32 = lambda *v: struct.pack('<%dI' % len(v), *v)
u64 = lambda *v: struct.pack('<%dQ' % len(v), *v)
cstr = lambda s: s.encode() + b'\0'


def node(name, props=(), children=()):
    n = adt.Node()
    n.props = [('name', 0, cstr(name))] + [(k, 0, v) for k, v in props]
    n.children = list(children)
    return n


def build(seed=None, qemu=False, highmem=False, cactus=False, dandelion=False, wlan=False, xr=False, scale=None):
    """qemu=True: same tree, but with QEMU virt's GIC addresses and CNTFRQ (tools/qemu-sweet.py).
    cactus=True: Redmi 6A (MT6765, 2GB, 720x1440) instead of sweet.
    dandelion=True: Redmi 10A (MT6765, 3GB, 720x1600) instead of sweet."""
    if cactus and dandelion:
        raise ValueError('--cactus and --dandelion are mutually exclusive')
    mtk = cactus or dandelion
    if dandelion:
        phys_base, mem_size = DANDELION_PHYS_BASE, DANDELION_MEM_SIZE
        gicd, gicd_size, gicr, gicr_size = DANDELION_GICD, DANDELION_GICD_SIZE, DANDELION_GICR, DANDELION_GICR_SIZE
        timebase, vtimer = DANDELION_TIMEBASE, DANDELION_VTIMER_INTID
        fb, fb_size, fb_w, fb_h, fb_stride = DANDELION_FB, DANDELION_FB_SIZE, DANDELION_FB_W, DANDELION_FB_H, DANDELION_FB_STRIDE
    elif cactus:
        phys_base, mem_size = CACTUS_PHYS_BASE, CACTUS_MEM_SIZE
        gicd, gicd_size, gicr, gicr_size = CACTUS_GICD, CACTUS_GICD_SIZE, CACTUS_GICR, CACTUS_GICR_SIZE
        timebase, vtimer = CACTUS_TIMEBASE, CACTUS_VTIMER_INTID
        fb, fb_size, fb_w, fb_h, fb_stride = CACTUS_FB, CACTUS_FB_SIZE, CACTUS_FB_W, CACTUS_FB_H, CACTUS_FB_STRIDE
    else:
        phys_base, mem_size = (HIGH_PHYS_BASE, HIGH_MEM_SIZE) if highmem else (PHYS_BASE, MEM_SIZE)
        gicd, gicd_size, gicr, gicr_size = GICD, GICD_SIZE, GICR, GICR_SIZE
        timebase, vtimer = TIMEBASE, VTIMER_INTID
        fb, fb_size, fb_w, fb_h, fb_stride = FB, FB_SIZE, FB_W, FB_H, FB_STRIDE
    if qemu:
        gicd, gicd_size, gicr, gicr_size = QEMU_GICD, 0x10000, QEMU_GICR, 0x100000
        timebase, vtimer = QEMU_TIMEBASE, QEMU_VTIMER_INTID
    seed = seed if seed is not None else os.urandom(64)
    phandle = iter(range(1, 1000))
    ph = lambda: ('AAPL,phandle', u32(next(phandle)))
    fw_ver = 'dandelion-shim' if dandelion else ('cactus-shim' if cactus else 'sweet-shim')

    chosen = node('chosen', [
        ph(),
        ('dram-base', u64(phys_base)),
        ('dram-size', u64(mem_size)),
        ('random-seed', seed),
        ('debug-enabled', u32(1)),
        # Padded to 96 bytes: the dandelion shim writes LK's panel name
        # ("LCM <name>") into this value, which XNU prints as iBoot version.
        ('firmware-version', cstr(fw_ver).ljust(96, b'\0') if dandelion else cstr(fw_ver)),
        ('system-firmware-version', cstr(fw_ver)),
        # iBoot's SHA-384 of the boot manifest; /sbin/mount -P 1 exits unless
        # it exists (bind mounts /private/preboot/<hex>/usr/standalone/firmware,
        # tolerating a missing directory). Fixed stand-in value.
        ('boot-manifest-hash', BOOT_MANIFEST_HASH),
        # libimg4 (cryptexd) aborts "failed to get crypto algorithm" without
        # it; real A11+ device trees say sha2-384.
        ('crypto-hash-method', cstr('sha2-384')),
        # MobileGestalt's screen class: display-scale (u32, default 0) comes
        # from /chosen, the pixel size from IOMobileFramebuffer. Scale 0 makes
        # SpringBoard's FBSDisplayMode "infxinf@0x" invalid. 1080x2400 @3x =
        # 360x800 points (like iPhone X class devices).
        ('display-scale', u32(scale if scale else (2 if (cactus or xr) else 3))),
        # XNU derives IOPlatformUUID (gethostuuid) from these on arm; without
        # them CFPreferences cannot use kCFPreferencesCurrentHost (no ByHost
        # files), so e.g. DataMigration never records LastSystemVersion and
        # migrates on every boot. Synthetic ECID (not the phone's); chip-id
        # of the A11 that the iPhone X userland expects.
        ('unique-chip-id', struct.pack('<Q', SWEET_ECID)),
        ('chip-id', u32(0x8015)),
        # Security status as on a dev-fused, undemoted board (tuple 0,0,1,1):
        # MobileGestalt reads these from /chosen, and mobileactivationd's
        # DeviceType then takes its native "Hactivation" branch (state
        # Activated without an activation record; no SEP, no baseband here).
        ('certificate-production-status', u32(0)),
        ('effective-production-status-ap', u32(0)),
        ('certificate-security-mode', u32(1)),
        ('effective-security-mode-sep', u32(1)),
        # MAC addresses (iBoot fills these from syscfg WMac/BMac/EMac). Without
        # mac-address-wifi0 libMobileGestalt waits forever for an
        # IONetworkController to read it from (we have no Wi-Fi driver), so
        # lsd's first-boot seeding (installation identity) never finishes and
        # SpringBoard blocks on lsd. Fixed locally administered addresses.
        ('mac-address-wifi0', bytes.fromhex('02d4e1a50001')),
        ('mac-address-bluetooth0', bytes.fromhex('02d4e1a50002')),
        ('mac-address-ethernet0', bytes.fromhex('02d4e1a50003')),
    ], [node('memory-map', [ph()]),
        # Local boot policy (kern_csr.c): SIP relaxed like `csrutil disable`
        # (lp-sip0: untrusted kexts, unrestricted FS, task_for_pid, kernel
        # debugger, dtrace, nvram), lp-sip1: unauthenticated (unsealed) root.
        # The iOS shared cache is in no trust cache, so dyld can only map it
        # with CSR_ALLOW_UNRESTRICTED_FS (vm_unix.c shared region checks).
        node('asmb', [ph(), ('lp-sip0', u64(0x6f)), ('lp-sip1', u32(1))])])

    # Cactus base FDT has two four-core clusters: Aff1:Aff0 = 0:0..3, 1:0..3.
    # Presence in the generic FDT does not prove that all cores are enabled
    # on Redmi 6A; keep cpus=1 until the live topology is established.
    # SWEET's topology is different; QEMU uses one CPU.
    cpu_nodes = []
    for core in range(1 if qemu else 8):
        mpidr = ((core // 4) << 8 | (core % 4)) if mtk else (core << 8)
        cpu_nodes.append(node(f'cpu{core}', [
            ph(),
            ('device_type', cstr('cpu')),
            ('compatible', cstr('arm,cortex-a53' if mtk else 'qcom,kryo470') + cstr('ARM,v8')),
            ('reg', u32(mpidr)),
            ('cpu-id', u32(core)),   # descriptive: XNU assigns IDs by DT order
            ('cluster-id', u32(core // 4 if mtk else 0)),
            ('cluster-type', u32(0)),  # homogeneous CLUSTER_TYPE_SMP, not AMP
            ('die-cluster-id', u32(0)),
            ('cluster-core-id', u32(core % 4 if mtk else core)),
            ('l2-cache-id', u32(core)),  # distinct per-core L2 nodes in live FDT
            ('l3-cache-id', u32(0)),     # shared L3
            ('state', cstr('running' if core == 0 else 'stopped')),
            ('timebase-frequency', u32(timebase)),
            ('clock-frequency', u32(2000000000 if mtk else (2304000000 if core >= 6 else 1804800000))),
            ('bus-frequency', u32(100000000)),
            ('memory-frequency', u32(1600000000 if mtk else 1866000000)),
            ('peripheral-frequency', u32(timebase)),
            ('fixed-frequency', u32(timebase)),
        ]))
    cpus = node('cpus', [ph(), ('#address-cells', u32(1)),
                         ('#size-cells', u32(0))], cpu_nodes)

    gic = node('gic', [
        ph(),
        ('compatible', cstr('arm,gic-v3')),
        ('interrupt-controller', b''),
        ('virtual-timer-intid', u32(vtimer)),
        ('reg', u64(gicd - SOC_BASE, gicd_size, gicr - SOC_BASE, gicr_size)),
    ])
    arm_io = node('arm-io', [
        ph(),
        ('device_type', cstr('sweet-io')),
        ('compatible', cstr('sweet-io') + cstr('arm-io')),
        ('#address-cells', u32(2)),
        ('#size-cells', u32(2)),
        ('ranges', u64(0, SOC_BASE, 0x100000000 - SOC_BASE)),
    ], [gic,
        # No hardware: watchdogd checks IODeviceTree:/arm-io/wdt for no-pmu and
        # otherwise crashes trying to set the PMU boot stage (customer builds
        # ignore the -wdt_no_pmu boot-arg).
        node('wdt', [ph(), ('no-pmu', u32(1))]),
    ] + ([
        # --wlan: launchd loads wifid only when the tree has a "wlan" (or
        # "marconi-wifi") node (_LimitLoadToDeviceTree). Only for kernels with
        # en0 and its IOKit stand-ins (dandelion, patch 0152, dwlan=3).
        node('wlan', [ph(), ('device_type', cstr('wlan'))]),
    ] if wlan else []) + [
        # Main display: IOMobileFramebuffer.framework counts /arm-io children
        # with this device_type and reads the canvas size from the node
        # (the presented iPhone X size, see SweetFramebuffer.cpp);
        # the kernel's AppleCLCD matches the compatible string.
        node('disp0', [
            ph(),
            ('device_type', cstr('display-subsystem')),
            ('compatible', cstr('sweet,display')),
            ('canvas-width', u32(828 if xr else 1125)),
            ('canvas-height', u32(1792 if xr else 2436)),
        ])])

    fbcon = node('sweet-fbcon', [
        ph(),
        ('reg', u64(fb, fb_size)),
        ('width', u32(fb_w)),
        ('height', u32(fb_h)),
        ('stride', u32(fb_stride)),
    ])

    # bsd/dev/sweet_ufs.c: the UFS host ABL leaves running (absolute physical reg).
    ufs = node('sweet-ufs', [
        ph(),
        ('compatible', cstr('qcom,ufshc')),
        ('reg', u64(UFS, UFS_SIZE)),
    ])

    # bsd/dev/dandelion_msdc.c: MT6765 MSDC0 internal eMMC the bootloader leaves
    # initialised (absolute physical reg).
    msdc = node('dandelion-msdc', [
        ph(),
        ('compatible', cstr('mediatek,msdc')),
        ('reg', u64(DANDELION_MSDC0, DANDELION_MSDC0_SIZE)),
    ])

    # pmap_compute_max_asids requires the node even when no overrides are set.
    # An absent pmap-max-asids property selects XNU's own MAX_ASIDS default.
    # No effaceable storage: keybagd then reads /private/var/keybags/systembag.kb
    # as a plain plist instead of decrypting it with the effaceable key.
    defaults = node('defaults', [ph(), ('no-effaceable-storage', u32(1))])

    # MobileGestalt HomeButtonType = IODeviceTree:/buttons home-button-type
    # (D22AP: 2, no Home button; absent = 0 = Home-button device).
    buttons = node('buttons', [
        ph(),
        ('button-names', cstr('volup') + cstr('voldown') + cstr('hold')),
        ('home-button-type', u32(2)),
        ('opposed-power-vol-buttons', u32(1)),
    ])

    product_props = d22ap_product()
    # The panel is 8-bit sRGB. With the iPhone X's 'P3', WebKit renders page
    # tiles into 10-bit surfaces this kernel does not provide and Safari pages
    # stay blank (ios-sunstone tools/mkadt.py).
    if dandelion and product_props:
        product_props = [(k, cstr('sRGB') if k == 'artwork-display-gamut' else v) for k, v in product_props]
    # --xr: describe the screen as an iPhone XR (828x1792 @2x) over the iPhone X
    # userland (the XR's own iOS is arm64e). Only the screen and name keys of the
    # real N841AP tree are taken; needs a kernel with boot-arg dxr=1.
    if xr and product_props:
        xr_props = dict(d22ap_product(os.path.join(os.path.dirname(D22AP_ADT), 'n841ap.adt')) or [])
        if not xr_props:
            raise SystemExit('--xr needs research/ipsw-x/n841ap.adt')
        take = ('artwork-device-subtype', 'artwork-scale-factor', 'compatible-device-fallback',
                'display-corner-radius', 'large-format-phone', 'product-description', 'product-name')
        drop = ('oled-display', 'supports-burnin-mitigation')
        product_props = [(k, v) for k, v in product_props if k not in take and k not in drop]
        product_props += [(k, xr_props[k]) for k in take if k in xr_props]
    product = [node('product', [ph()] + product_props)] if product_props else []

    # Identity of the iPhone X whose userland runs here: compatible[0] is
    # hw.model/hw.target (D22AP), model is hw.machine/hw.product
    # (iPhone10,3). 'xiaomi,sweet' stays for SweetPlatformExpert matching.
    soc = (cstr('mediatek,MT6765') + cstr('mediatek,mt6765')) if mtk else cstr('qcom,sm7150')
    return node('device-tree', [
        ph(),
        ('compatible', cstr('D22AP') + cstr('iPhone10,3') + cstr('xiaomi,sweet') + soc + cstr('AppleARM')),
        ('model', cstr('iPhone11,8' if xr else 'iPhone10,3')),
        ('target-type', cstr('D22')),
        ('target-sub-type', cstr('D22AP')),
        ('manufacturer', cstr('Apple Inc.')),
        ('#address-cells', u32(2)),
        ('#size-cells', u32(2)),
    ], [chosen, defaults, cpus, arm_io, fbcon, buttons] + product + ([] if (qemu or mtk) else [ufs]) + ([msdc] if dandelion else []))


if __name__ == '__main__':
    root = build(qemu='--qemu' in sys.argv, highmem='--highmem' in sys.argv,
                 cactus='--cactus' in sys.argv, dandelion='--dandelion' in sys.argv,
                 wlan='--wlan' in sys.argv, xr='--xr' in sys.argv,
                 scale=next((int(a[8:]) for a in sys.argv if a.startswith('--scale=')), None))
    blob = adt.serialize(root)
    open(sys.argv[1], 'wb').write(blob)
    if '--dump' in sys.argv:
        adt.dump(adt.parse(blob)[0])
    print(f'{sys.argv[1]}: {len(blob)} bytes', file=sys.stderr)

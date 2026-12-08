#!/usr/bin/env python3
"""Apply Dandelion root-image batch edits to a mounted iOS root (run as root)."""
import os
import plistlib
import shutil
import sys

FW_SRC = "/home/alvaro/redmi10a-xnu/backup/firmware"
CONNSYS_FILES = [
    "WIFI_RAM_CODE_soc1_0_1_1.bin",
    "soc1_0_patch_mcu_1_1_hdr.bin",
    "soc1_0_ram_bt_1_1_hdr.bin",
    "soc1_0_ram_mcu_1_1_hdr.bin",
    "soc1_0_ram_wifi_1_1_hdr.bin",
]
GL_FILES = ["libOSMesa.8.dylib", "libvulkan_powervr_mesa.dylib",
            "libdandelion-gl.dylib"]


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} MOUNTED_ROOT", file=sys.stderr)
        return 1
    root = sys.argv[1]

    # 1. Disable fairplayd.H2 via launchd Disabled overrides.
    disabled_dir = os.path.join(root, "private/var/db/com.apple.xpc.launchd")
    os.makedirs(disabled_dir, exist_ok=True)
    os.chown(disabled_dir, 0, 0)
    os.chmod(disabled_dir, 0o755)
    disabled_path = os.path.join(disabled_dir, "disabled.plist")
    data = {}
    if os.path.exists(disabled_path):
        with open(disabled_path, "rb") as f:
            data = plistlib.load(f)
    data["com.apple.fairplayd.H2"] = True
    with open(disabled_path, "wb") as f:
        plistlib.dump(data, f, fmt=plistlib.FMT_XML)
    os.chown(disabled_path, 0, 0)
    os.chmod(disabled_path, 0o644)
    print("launchd overrides:", disabled_path)

    # 2. /private/var/vm for swap/compressor.
    vm_dir = os.path.join(root, "private/var/vm")
    os.makedirs(vm_dir, exist_ok=True)
    os.chown(vm_dir, 0, 0)
    os.chmod(vm_dir, 0o755)
    print("vm dir:", vm_dir)

    # 3. Touch firmware.
    touch_dir = os.path.join(root, "usr/share/firmware/touch")
    os.makedirs(touch_dir, exist_ok=True)
    os.chown(touch_dir, 0, 0)
    os.chmod(touch_dir, 0o755)
    dst_touch = os.path.join(touch_dir, "novatek_ts_hlt_fw.bin")
    shutil.copyfile(os.path.join(FW_SRC, "novatek_ts_hlt_fw.bin"), dst_touch)
    os.chown(dst_touch, 0, 0)
    os.chmod(dst_touch, 0o644)
    print("touch fw:", dst_touch)

    # 4. CONNSYS Wi-Fi/BT firmware.
    connsys_dir = os.path.join(root, "usr/share/firmware/connsys")
    os.makedirs(connsys_dir, exist_ok=True)
    os.chown(connsys_dir, 0, 0)
    os.chmod(connsys_dir, 0o755)
    for name in CONNSYS_FILES:
        dst = os.path.join(connsys_dir, name)
        shutil.copyfile(os.path.join(FW_SRC, name), dst)
        os.chown(dst, 0, 0)
        os.chmod(dst, 0o644)
        print("connsys fw:", dst)

    # 5. PowerVR GE8320 firmware and shader store (dgpu=2).
    gpu_dir = os.path.join(root, "usr/share/firmware/gpu")
    os.makedirs(gpu_dir, exist_ok=True)
    os.chown(gpu_dir, 0, 0)
    os.chmod(gpu_dir, 0o755)
    # rgx.fw.22.87.104.18 is the DDK 1.11 firmware of dgpu=3 and up (patch 0151).
    for name in ("rgx.fw", "rgx.sh", "rgx.fw.22.87.104.18"):
        dst = os.path.join(gpu_dir, name)
        shutil.copyfile(os.path.join(FW_SRC, name), dst)
        os.chown(dst, 0, 0)
        os.chmod(dst, 0o644)
        print("gpu fw:", dst)

    # 6. Library the kernel inserts into BlueTool with dbt=1 (patch 0143).
    dst = os.path.join(root, "usr/lib/libdandelionbt.dylib")
    shutil.copyfile(os.path.join(FW_SRC, "libdandelionbt.dylib"), dst)
    os.chown(dst, 0, 0)
    os.chmod(dst, 0o755)
    print("bt library:", dst)

    # 6b. GPU userspace: the OpenGL ES layer the kernel inserts into backboardd
    # (dgl=1, patch 0167), Mesa Zink and the PowerVR Vulkan driver. Without them
    # the interface is drawn in software.
    gl_dir = os.path.join(root, "private/var/dandelion-gl")
    os.makedirs(gl_dir, exist_ok=True)
    os.chown(gl_dir, 0, 0)
    os.chmod(gl_dir, 0o755)
    for name in GL_FILES:
        dst = os.path.join(gl_dir, name)
        shutil.copyfile(os.path.join(FW_SRC, "gl", name), dst)
        os.chown(dst, 0, 0)
        os.chmod(dst, 0o755)
        print("gpu library:", dst)

    # 7. Optional: a network to join at boot without Settings (patch 0146,
    # dwlan=3). Two lines, name then passphrase; private, never committed.
    given = os.path.join(FW_SRC, "wifi-network")
    if os.path.exists(given):
        dst = os.path.join(connsys_dir, "wifi-network")
        shutil.copyfile(given, dst)
        os.chown(dst, 0, 0)
        os.chmod(dst, 0o600)
        print("wifi network:", dst)

    # 8. Optional, development only: the Wi-Fi test agent (tools/agent). It runs
    # as root whatever the PC holding agent-key sends, so it is installed only
    # when that key exists, and removed again when it does not.
    agent_dir = os.path.join(root, "usr/local/dandelion")
    launchd = os.path.join(root, "System/Library/xpc/launchd.plist")
    job_key = "/System/Library/LaunchDaemons/com.dandelion.agent.plist"
    wanted = os.path.exists(os.path.join(FW_SRC, "agent-key"))
    with open(launchd, "rb") as f:
        plist = plistlib.load(f)
    if wanted:
        os.makedirs(agent_dir, exist_ok=True)
        os.chown(agent_dir, 0, 0)
        os.chmod(agent_dir, 0o755)
        for src, name, mode in (("dandelion-agent", "agent", 0o755),
                                ("agent-key", "agent-key", 0o600),
                                ("agent-conf", "agent-conf", 0o600)):
            dst = os.path.join(agent_dir, name)
            shutil.copyfile(os.path.join(FW_SRC, src), dst)
            os.chown(dst, 0, 0)
            os.chmod(dst, mode)
        plist["LaunchDaemons"][job_key] = {
            "Label": "com.dandelion.agent",
            "ProgramArguments": ["/usr/local/dandelion/agent"],
            "RunAtLoad": True,
            "KeepAlive": True,
            "UserName": "root",
            "StandardOutPath": "/dev/console",
            "StandardErrorPath": "/dev/console",
        }
    else:
        plist["LaunchDaemons"].pop(job_key, None)
        shutil.rmtree(agent_dir, ignore_errors=True)
    with open(launchd, "wb") as f:   # keeps the file's owner and mode
        plistlib.dump(plist, f, fmt=plistlib.FMT_BINARY)
    print("test agent:", "installed" if wanted else "absent")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

# msm8937-xtc-onux-bootstrap

Device-specific rescue initramfs bootstrap for the **XTC Z8A** (`msm8937`, armv7). The repository builds a minimal Android-side rescue environment as a `newc` cpio ramdisk, repacks it into the device's stock boot image, and exposes a kernel-console shell plus an optional RNDIS/ADB gadget for inspection and recovery.

This is **not** a generic platform core, a normal userspace, or a clean-room source tree. It is early-boot bootstrap work centered on a custom static `/init`, a hand-assembled minirootfs template, and a small set of PowerShell build/repack scripts.

To avoid redistribution and licensing problems, this repo is intended to version only authored source, scripts, and text templates. The local `prebuilt/` input set and the binary-heavy `minirootfs` fs-layer are expected to be prepared by each user from their own device dump or from a separately distributed release bundle.

## Target device profile

| Field | Value |
| --- | --- |
| Model | XTC Z8A |
| SoC | `msm8937` |
| ABI | `armeabi-v7a` |
| Kernel | `4.9.193-perf` |
| Boot partition | `/dev/block/mmcblk0p32` |
| Recovery partition | `/dev/block/mmcblk0p33` |
| System partition | `/dev/block/mmcblk0p35` |
| Vendor partition | `/dev/block/mmcblk0p36` |
| Userdata partition | `/dev/block/mmcblk0p57` |

## Prerequisites

- **PowerShell** for the build/repack scripts in `tools/`.
- **WSL** with `arm-linux-gnueabihf-g++` available as root. `tools/build-minirootfs.ps1` invokes it directly to compile the static `/init`, `/system/bin/su`, and `/system/bin/wcnss-bootstrap`.
- **`magiskboot.exe`** on `PATH`. Both build and repack flows depend on it.
- A locally prepared `prebuilt/` tree containing device-derived boot inputs and third-party helper binaries.
- A locally prepared `minirootfs` fs-layer containing the non-authored packaged files that are intentionally excluded from version control here.

## Prepare local inputs

This repo does not try to redistribute the full device-derived build inputs.

- `prebuilt/` should be populated locally with the stock `boot.img`, extracted ramdisk references, and any third-party or device-derived helper binaries required by `tools/build-minirootfs.ps1`.
- The binary-heavy portion of `minirootfs/` should also be populated locally. That includes compiled outputs and packaged prebuilts such as `minirootfs/init`, `minirootfs/system/bin/{busybox,adbd,getprop,setprop,resetprop,ueventd,su,wcnss-bootstrap}`, and any packaged firmware files.
- Only the authored text/config skeleton under `minirootfs/` is meant to live in git in this repo.
- If you publish releases, ship the `prebuilt` bundle and fs-layer separately from the source repository.

## Build the minirootfs ramdisk

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\build-minirootfs.ps1
```

Produces:

- `out/minirootfs-z8a-armv7.cpio`
- `out/minirootfs-z8a-armv7.cpio.gz`
- rebuilt `minirootfs/init`, `minirootfs/system/bin/su`, `minirootfs/system/bin/wcnss-bootstrap`

## Repack the boot image with the custom ramdisk

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\repack-minirootfs-boot.ps1
```

Produces:

- `out/new-boot.img`

## Rebuild only the custom `/init`

The build script compiles `minirootfs-src/init.cpp` into `minirootfs/init` via WSL. Use this when iterating on early userspace behavior without changing packaging logic:

```powershell
wsl -u root bash -lc "arm-linux-gnueabihf-g++ -static -Os -s -fno-exceptions -fno-rtti -o '/mnt/d/nd07-onux-kernel/minirootfs/init' '/mnt/d/nd07-onux-kernel/minirootfs-src/init.cpp'"
```

## Flash after verifying the output image

```powershell
adb push .\out\new-boot.img /data/local/tmp/
adb shell su -c 'dd if=/data/local/tmp/new-boot.img of=/dev/block/mmcblk0p32'
```

## Repository layout

```
.
├── minirootfs-src/        Authored C++ source for the rescue PID 1 and helpers
│   ├── init.cpp           Custom static init replacement (becomes /init)
│   ├── su.cpp             /system/bin/su helper
│   └── wcnss-bootstrap.cpp  /system/bin/wcnss-bootstrap helper
├── minirootfs/            Local ramdisk fs-layer workspace
│   ├── default.prop       Authored template kept in git
│   ├── ueventd.rc         Authored template kept in git
│   ├── etc/               Authored config kept in git
│   ├── sbin/              Empty mountpoint reserved for `/data/onux/sbin`
│   ├── service.d/         Authored boot hooks kept in git
│   └── system/bin/        Mixed local fs-layer content; only selected scripts are kept in git
├── prebuilt/              Local-only device-derived and third-party input bundle
├── tools/
│   ├── build-minirootfs.ps1     Assembles minirootfs, compiles /init, writes newc cpio
│   └── repack-minirootfs-boot.ps1  Swaps ramdisk into stock boot image
├── out/                   Generated output tree (not version controlled)
├── CLAUDE.md              Agent-facing repo guide
└── README.md              This file
```

## Runtime model inside the ramdisk

`minirootfs-src/init.cpp` is a custom static init replacement, not a wrapper around Android init. Its startup flow is:

1. Set up a minimal environment and attach stdio to `ttyMSM0`/console.
2. Mount `devtmpfs`, `proc`, `sysfs`, `selinuxfs`, `/tmp`, and `/run`.
3. Create essential device nodes manually, launch `/system/bin/ueventd`, and repair core `/dev`, `/proc`, and `/sys` permissions.
4. Wait for key nodes such as `/dev/block/mmcblk0p57` and `/dev/ttyMSM0`.
5. Mount stock support partitions, then mount userdata at `/data`.
6. Bind `/data/onux/{bin,sbin,etc,opt,lib,usr,var,root,home}` onto the live rootfs when present.
7. Expose packaged firmware, install BusyBox applet symlinks in `/system/bin`, and start `service.d` plus the `su` server.
8. Start the USB gadget stack that combines RNDIS networking with FunctionFS ADB when available.
9. Start an interactive BusyBox shell on `ttyMSM0`, then hand off to `/sbin/init`, `/bin/init`, or `/system/bin/init` if one exists.

### USB and shell access

The rescue environment does not rely on Android framework services. Instead, `init.cpp` configures configfs directly:

- creates `rndis.rndis` and `ffs.adb` gadget functions
- starts `/system/bin/adbd` manually
- binds the gadget controller from kernel cmdline or defaults to `msm_hsusb`
- assigns `192.168.7.2/24` to `rndis0` and `usb0`
- starts BusyBox `udhcpd`
- exposes a raw BusyBox interactive shell on TCP port `2323`

If ADB is failing, inspect this path first: gadget setup, FunctionFS endpoint readiness, and the manually launched `/system/bin/adbd` process are all owned by `init.cpp`, not Android init rc files.

## Redistribution and licensing

This project is licensed under the **GNU General Public License v3**. See `LICENSE` for the full text.

However, the working tree relies on device-derived and third-party materials that carry their own licensing and redistribution constraints. Before any broad redistribution:

- **`prebuilt/`** is intentionally ignored by git in this repo. Users should source and review those materials themselves, or obtain them from a separate release bundle that is handled outside the source repository.
- **The binary-heavy `minirootfs` fs-layer** is also intentionally excluded from git here. Only the authored text/config skeleton is versioned. Users should populate packaged binaries, firmware, and other non-source files locally or from a separate release bundle.
- **`out/`** is disposable generated output and is excluded from version control.

## Validation

There is no dedicated lint or automated test suite in this repo. Validation is primarily:

1. rebuild the ramdisk
2. repack the boot image if needed
3. inspect produced files in `out/`
4. boot/flash on the target device and verify console, ADB, and RNDIS behavior

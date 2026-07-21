# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Purpose

This repo builds a device-specific rescue initramfs for the XTC Z8A (msm8937, armv7) and repacks it into a boot image. The output is meant to boot a minimal Android-side environment for inspection/recovery rather than a normal userspace.

## Common commands

### Build the minirootfs ramdisk
```powershell
powershell -ExecutionPolicy Bypass -File .\tools\build-minirootfs.ps1
```
Produces:
- `out/minirootfs-z8a-armv7.cpio`
- `out/minirootfs-z8a-armv7.cpio.gz`
- rebuilt `minirootfs/init`

### Repack the boot image with the custom ramdisk
```powershell
powershell -ExecutionPolicy Bypass -File .\tools\repack-minirootfs-boot.ps1
```
Produces:
- `out/new-boot.img`

### Rebuild only the custom `/init`
The build script compiles `minirootfs-src/init.cpp` into `minirootfs/init` via WSL:
```powershell
wsl -u root bash -lc "arm-linux-gnueabihf-g++ -static -Os -s -fno-exceptions -fno-rtti -o '/mnt/d/nd07-onux-kernel/minirootfs/init' '/mnt/d/nd07-onux-kernel/minirootfs-src/init.cpp'"
```
Use this when iterating on early userspace behavior without changing packaging logic.

### Inspect current repo layout
```bash
ls -Rlha
```

## Required tooling

- PowerShell for the build/repack scripts in `tools/`
- WSL with `arm-linux-gnueabihf-g++` available as root; `tools/build-minirootfs.ps1` invokes it directly
- `magiskboot.exe` on `PATH`; both build and repack flows depend on it

## Architecture

### Source of truth
- `minirootfs-src/init.cpp` is the main hand-written logic for the rescue environment. It becomes PID 1 inside the ramdisk.
- `minirootfs/` is the filesystem template that gets packed into the cpio archive.
- `tools/build-minirootfs.ps1` assembles that template, copies required prebuilts, compiles `/init`, and writes a `newc` cpio archive manually.
- `tools/repack-minirootfs-boot.ps1` swaps the stock ramdisk in `prebuilt/boot.img` with the generated cpio and repacks the boot image.

### Runtime model inside the ramdisk
`minirootfs-src/init.cpp` is a custom static init replacement, not a wrapper around Android init. Its startup flow is:
1. Set up a minimal environment and attach stdio to `ttyMSM0`/console.
2. Mount `devtmpfs`, `proc`, `sysfs`, `selinuxfs`, `/tmp`, and `/run`.
3. Create essential device nodes manually, then launch `/sbin/ueventd` so more nodes appear.
4. Wait for key nodes such as `/dev/block/mmcblk0p57` and `/dev/ttyMSM0`.
5. Mount userdata at `/data`.
6. Make `/system/bin` point at `/bin`, then install BusyBox applet symlinks so shell utilities resolve as expected.
7. Start a USB gadget stack that combines RNDIS networking with FunctionFS ADB when available.
8. Start an interactive BusyBox shell on `ttyMSM0` and then idle forever.

### USB and shell access
The rescue environment does not rely on Android framework services. Instead, `init.cpp` configures configfs directly:
- creates `rndis.rndis` and `ffs.adb` gadget functions
- starts `/sbin/adbd` manually
- binds the gadget controller from kernel cmdline or defaults to `msm_hsusb`
- assigns `192.168.7.2/24` to `rndis0` and `usb0`
- starts BusyBox `udhcpd`
- exposes a raw BusyBox interactive shell on TCP port `2323`

If ADB is failing, inspect this path first: gadget setup, FunctionFS endpoint readiness, and the manually launched `/sbin/adbd` process are all owned by `init.cpp`, not Android init rc files.

### Filesystem contents and prebuilts
- `minirootfs/bin/busybox` is copied from `prebuilt/busybox-armv7-static`
- `minirootfs/sbin/adbd` is copied from `prebuilt/ramdisk/sbin/adbd`
- `minirootfs/sbin/ueventd` and `minirootfs/ueventd.rc` are copied from `prebuilt/`
- `prebuilt/ramdisk/` is the extracted stock ramdisk used as reference material, not the directory the new ramdisk is packed from
- `out/boot-repack-work/` is disposable repack scratch space

## Important implementation details

- The cpio archive is written by custom PowerShell in `tools/build-minirootfs.ps1`; if permissions or executability inside the ramdisk look wrong, inspect `Get-Mode` and `Write-NewcEntry` there first.
- The build script currently does **not** enable the BusyBox applet symlink insertion path through `magiskboot cpio`; that block is intentionally disabled in the script.
- Instead, applet symlinks are created at boot by `install_busybox_applets()` in `minirootfs-src/init.cpp`.
- `start_console_shell_if_available()` launches `/bin/busybox sh -i` on `ttyMSM0`; this repo expects early debugging to happen through the serial/kernel console when USB is incomplete.
- `minirootfs/sbin/rc.local` exists but is not currently invoked by `init.cpp`; do not assume shell hooks there affect boot unless you wire them in.

## Where to look when changing behavior

- Change boot-time logic, mounts, USB gadget setup, ADB startup, or console behavior in `minirootfs-src/init.cpp`.
- Change packaged files or default config in `minirootfs/`.
- Change archive layout, copied prebuilts, compiler flags, or file modes in `tools/build-minirootfs.ps1`.
- Change boot image repacking behavior in `tools/repack-minirootfs-boot.ps1`.

## Validation

There is no dedicated lint or automated test suite in this repo. Validation is primarily:
1. rebuild the ramdisk
2. repack the boot image if needed
3. inspect produced files in `out/`
4. boot/flash on the target device and verify console, ADB, and RNDIS behavior

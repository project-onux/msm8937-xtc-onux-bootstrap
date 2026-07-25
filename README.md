# msm8937-xtc-onux-bootstrap

Device-specific early-userspace bootstrap for the **XTC Z8A** (`msm8937`,
32-bit ARM). It builds a static custom `/init`, assembles a `newc` initramfs,
and replaces the stock boot image ramdisk while retaining the stock kernel,
DTB, command line, and boot-image metadata.

The resulting image is intended for temporary rescue/Linux bring-up with
`fastboot boot`. It is not a generic Android ROM, a complete Alpine rootfs, or
a replacement kernel tree.

## Device profile

| Field | Value |
| --- | --- |
| Model | XTC Z8A |
| SoC | `msm8937` / SDM429 family |
| Userspace ABI | ARM EABI5, hard-float (`arm-linux-gnueabihf`) |
| Kernel | `4.9.193-perf` |
| Boot partition | `/dev/block/mmcblk0p32` |
| Recovery partition | `/dev/block/mmcblk0p33` |
| System partition | `/dev/block/mmcblk0p35` |
| Vendor partition | `/dev/block/mmcblk0p36` |
| Userdata partition | `/dev/block/mmcblk0p57` |

## Build environment

The Makefile must run under Linux. WSL is supported, but invoking `make` from
PowerShell directly is not.

Required tools:

- GNU Make, Python 3, `find`, `cpio`, `gzip`, and standard core utilities
- `arm-linux-gnueabihf-g++` with static C++ runtime support
- Magisk `magiskboot` for unpacking and repacking the stock boot image
- `fastboot.exe` or a Linux `fastboot` for temporary device testing

Always export the cross compiler. GNU Make has a built-in `CXX=g++`, so relying
on the Makefile's conditional default can otherwise produce an x86-64 `/init`
that the device rejects with `ENOEXEC (-8)`.

```sh
export CXX=arm-linux-gnueabihf-g++
export MAGISKBOOT=/path/to/magiskboot
```

On WSL, `MAGISKBOOT` may point to a Windows executable through `/mnt`, for
example `/mnt/d/tools/magiskboot.exe`.

## Local inputs

Device-derived and third-party binary inputs are intentionally kept outside
the source history. Prepare `prebuilt/` locally or obtain the matching bundle
from a project release. The Makefile currently requires:

```text
prebuilt/
├── boot.img
├── busybox-armv7-static
├── getprop
├── resetprop
├── setprop
├── ueventd
└── ramdisk/
    ├── sbin/adbd
    └── ueventd.rc
```

The non-source minirootfs fs-layer must likewise be populated locally or from
a separate release bundle. Extract it into `minirootfs/` without replacing the
authored configuration and service scripts unless the bundle explicitly calls
for that.

The Alpine/Onux rootfs is not embedded in the boot image. Put its directories
under the configured device-side mount path, `/data/onux` by default:

```text
/data/onux/{bin,sbin,etc,opt,lib,usr,var,root,home}
```

At boot these directories are bind-mounted onto their corresponding root
paths. A different base directory can be selected with `CONFIG_MOUNT_DIR`.

## Configure

Generate the default configuration and optionally edit it:

```sh
make defconfig
make menuconfig
```

Configuration is stored in `.config` and converted to
`include/generated/autoconf.h` during the build.

| Option | Purpose |
| --- | --- |
| `CONFIG_SU` | Install and start the built-in root command service |
| `CONFIG_PREMOUNT` | Define ordered early partition mounts |
| `CONFIG_MOUNT` | Enable Onux/Alpine bind mounts |
| `CONFIG_MOUNT_DIR` | Set the device-side rootfs base directory |
| `CONFIG_TIMED` | Restore and persist the Android-style RTC offset |
| `CONFIG_INIT` | Set the real-init handoff search order; empty disables handoff |

`CONFIG_PREMOUNT` is a semicolon-separated list using this syntax:

```text
mount,<ro|rw>,<source>,<target>[,<fstype>[,<options>]]
```

The default mounts firmware and DSP read-only, then mounts persist and userdata
read-write. Do not quote individual entries inside `.config`; the complete
value is already a Kconfig string.

## Build and package

Build the binaries only:

```sh
make
```

Build, install the generated binaries into the minirootfs, create the cpio,
and repack the stock boot image:

```sh
make install
```

If the compiler or build flags changed, force a full rebuild so stale host
binaries are not reused:

```sh
make -B install
```

Important outputs:

```text
out/build/init
out/build/su
out/build/wcnss-bootstrap
out/minirootfs-z8a-armv7.cpio
out/minirootfs-z8a-armv7.cpio.gz
out/new-boot.img
```

Confirm the PID 1 binary before booting:

```sh
file out/build/init minirootfs/init
```

Both files must report a 32-bit ARM executable, not x86-64.

## Temporary boot

Boot the generated image without writing either boot slot or partition:

```powershell
fastboot.exe boot out/new-boot.img
```

This project does not recommend flashing while bring-up is in progress. Keep a
known-good stock boot image available and inspect `kdmesg` after any panic.

## Runtime flow

The custom static `/init` remains PID 1 until it optionally hands off to the
configured Linux init. Its main sequence is:

1. Mount `devtmpfs`, `proc`, `sysfs`, `selinuxfs`, `/tmp`, `/run`, and `devpts`.
2. Create essential device nodes, start the vendor `ueventd`, and repair core
   `/dev`, `/proc`, and `/sys` permissions.
3. Execute `CONFIG_PREMOUNT`, including the `/data` and `/persist` mounts.
4. Bind the configured Onux rootfs directories onto `/bin`, `/sbin`, `/etc`,
   `/opt`, `/lib`, `/usr`, `/var`, `/root`, and `/home`.
5. Restore wall time from the PM660 RTC plus the persisted Android/Onux offset.
6. Create `/system/bin/sh -> /system/bin/busybox`, then start all executable or
   shell service hooks in `/service.d` asynchronously.
7. Start the optional SU service, RNDIS networking, FunctionFS ADB, DHCP, a TCP
   shell on port `2323`, and a local serial-console shell.
8. Try the comma-separated paths in `CONFIG_INIT`; if none can execute, keep
   the bootstrap init alive.

The adbd binary expects `/system/bin/sh`. The bootstrap creates only this one
BusyBox link; it does not populate `/system/bin` with every BusyBox applet.

## Repository layout

```text
.
├── Kconfig                 Bootstrap configuration definitions
├── Makefile                Linux-only build, install, cpio, and boot repack
├── scripts/kconfig/        Small Kconfig-compatible configuration frontend
├── minirootfs-src/         C++ sources for init, su, and WCNSS bootstrap
├── minirootfs/             Authored skeleton plus local fs-layer workspace
├── prebuilt/               Local device/third-party inputs, ignored by Git
├── tools/                  Legacy PowerShell bring-up helpers
├── include/                Generated configuration headers, ignored by Git
└── out/                    Disposable build and repack output, ignored by Git
```

The PowerShell scripts under `tools/` are retained for historical bring-up and
comparison. The supported build path is the root Makefile.

## Licensing

Authored project code is licensed under the GNU General Public License v3; see
`LICENSE`. Stock boot images, firmware, Android binaries, BusyBox builds, and
other local fs-layer files retain their own licenses. Review those terms before
creating or publishing a separate prebuilt/fs-layer release bundle.

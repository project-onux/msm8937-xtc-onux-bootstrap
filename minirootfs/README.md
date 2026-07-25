## Device-adapted minirootfs

Target device profile:

- Model: `XTC Z8A`
- SoC: `msm8937`
- ABI: `armeabi-v7a`
- Kernel: `4.9.193-perf`
- Boot partition: `/dev/block/mmcblk0p32`
- Recovery partition: `/dev/block/mmcblk0p33`
- System partition: `/dev/block/mmcblk0p35`
- Vendor partition: `/dev/block/mmcblk0p36`
- Userdata partition: `/dev/block/mmcblk0p57`

This rootfs is a small rescue/initramfs environment for the connected device. It uses the device's own Magisk static BusyBox binary as `/bin/busybox`, builds a static C++ `/init` with the cross compiler, mounts the Android partitions that are useful for inspection, and drops into a shell on the kernel console.

Build and package from the repository root with the supported Makefile flow:

```sh
make install
```

Important outputs:

```text
out/minirootfs-z8a-armv7.cpio
out/minirootfs-z8a-armv7.cpio.gz
out/new-boot.img
```

Flash or boot only after verifying the output image:

```powershell
fastboot.exe boot out/new-boot.img
```

The shell is opened on `ttyMSM0`. If you need `adbd` inside the ramdisk, ensure the matching prebuilt binary is present under `prebuilt/ramdisk/sbin/adbd` so the Makefile can install it into the packaged rootfs.

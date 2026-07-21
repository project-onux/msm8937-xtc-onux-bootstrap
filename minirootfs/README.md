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

This rootfs is a small rescue/initramfs environment for the connected device. It uses the device's own Magisk static BusyBox binary as `/bin/busybox`, builds a static C++ `/init` with the WSL cross compiler, mounts the Android partitions that are useful for inspection, and drops into a shell on the kernel console.

Build:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\build-minirootfs.ps1
```

Repack boot image with this ramdisk:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\repack-minirootfs-boot.ps1
```

Flash after verifying the output image:

```powershell
adb push .\out\boot-minirootfs-z8a.img /data/local/tmp/
adb shell su -c 'dd if=/data/local/tmp/boot-minirootfs-z8a.img of=/dev/block/mmcblk0p32'
```

The shell is opened on `ttyMSM0`. If you need `adbd` inside the ramdisk, add a compatible static `adbd` binary and start it from `rc.local`.

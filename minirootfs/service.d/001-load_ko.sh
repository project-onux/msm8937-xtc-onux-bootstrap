#!/system/bin/busybox sh

log() {
    echo "[001-load_ko] $*"
}

KVER="$(/system/bin/busybox uname -r)"
MODROOT="/lib/modules/$KVER"

log "start"

mkdir -p /vendor/lib /lib/modules "$MODROOT"
rm -f /vendor/lib/modules
ln -s "$MODROOT" /vendor/lib/modules
log "linked /vendor/lib/modules -> $MODROOT"
mkdir -p /system/lib
rm -f /system/lib/modules
ln -s "$MODROOT" /system/lib/modules
log "linked /system/lib/modules -> $MODROOT for BusyBox modprobe"

if [ -f "$MODROOT/modules.dep" ]; then
    log "loading audio module chain via BusyBox default module root"
    /system/bin/busybox modprobe -a \
        audio_apr audio_adsp_loader audio_q6_notifier audio_q6 \
        audio_usf audio_native audio_pinctrl_wcd audio_swr \
        audio_platform audio_swr_ctrl audio_wcd9xxx \
        audio_wcd_core audio_awinic882xx audio_xtc_tas2562 \
        audio_nxp9874 audio_fs19xx_dlkm audio_wsa881x_analog \
        audio_wsa881x audio_mbhc audio_stub audio_digital_cdc \
        audio_smartpa audio_analog_cdc audio_wcd_cpe audio_cpe_lsm \
        audio_wcd9335 audio_machine_sdm450 audio_machine_ext_sdm450
    log "audio modprobe exit=$?"
else
    log "skip audio modprobe, missing $MODROOT/modules.dep"
fi

adsp_wait=0
while [ ! -e /sys/kernel/boot_adsp/boot ] && [ "$adsp_wait" -lt 50 ]; do
    /system/bin/busybox sleep 0.1
    adsp_wait=$((adsp_wait + 1))
done
if [ -e /sys/kernel/boot_adsp/boot ]; then
    echo 1 > /sys/kernel/boot_adsp/boot
    log "booted ADSP after audio modules"
else
    log "ADSP boot node still missing after audio module load"
fi

if [ -f "$MODROOT/pronto_wlan.ko" ]; then
    if /system/bin/busybox pidof wcnss-bootstrap >/dev/null 2>&1; then
        log "wcnss-bootstrap already running"
    else
        /system/bin/wcnss-bootstrap </dev/null >/dev/null 2>&1 &
        log "started wcnss-bootstrap pid=$!"
    fi

    wcnss_wait=0
    while [ ! -e /dev/wcnss_ctrl ] && [ "$wcnss_wait" -lt 100 ]; do
        /system/bin/busybox sleep 0.1
        wcnss_wait=$((wcnss_wait + 1))
    done
    if [ -e /dev/wcnss_ctrl ]; then
        log "WCNSS ctrl channel ready after ${wcnss_wait}00ms"
        /system/bin/busybox sleep 5
        log "loading pronto_wlan.ko in normal mode"
        /system/bin/busybox insmod "$MODROOT/pronto_wlan.ko"
        wifi_rc=$?
        log "wifi insmod exit=$wifi_rc"
        if [ "$wifi_rc" -eq 0 ]; then
            /system/bin/busybox ip link set wlan0 up
            log "wlan0 link-up exit=$?"
        fi
    else
        log "skip wifi insmod, WCNSS ctrl channel did not appear"
    fi
else
    log "skip wifi insmod, missing $MODROOT/pronto_wlan.ko"
fi

log "done"

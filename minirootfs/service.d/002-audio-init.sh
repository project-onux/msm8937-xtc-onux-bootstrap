#!/system/bin/busybox sh

log() {
    echo "[002-audio-init] $*"
}

log "start"

if [ -x /system/bin/onux-audio-init ]; then
    /system/bin/onux-audio-init &
    log "launched onux-audio-init pid=$!"
else
    log "onux-audio-init not found"
fi

log "done"

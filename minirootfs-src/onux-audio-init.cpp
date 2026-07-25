// onux-audio-init: set ALSA mixer routes for playback and capture on the
// sdm429-qrd-snd-card-AW without depending on tinymix or libasound.
//
// Waits for /dev/snd/controlC0, enumerates controls via the ALSA control
// ioctl ABI, and sets the verified mixer routes for AW882xx speaker
// playback and DMIC1 capture.

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <sound/asound.h>

namespace {

struct ControlSetting {
    const char* name;
    const char* str_value;   // for enum controls
    long int_value;          // for boolean/integer controls
    bool is_integer;
};

const ControlSetting kSettings[] = {
    {"aw_dev_0_prof",                          "Music",   0, false},
    {"aw_dev_0_switch",                        "Enable",  0, false},
    {"aw_dev_0_monitor",                       "Enable",  0, false},
    {"MI2S_RX Channels",                       "Two",     0, false},
    {"MI2S_TX Channels",                       "Two",     0, false},
    {"QUAT_MI2S_RX Audio Mixer MultiMedia1",   nullptr,   1, true},
    {"PRI_MI2S_RX Audio Mixer MultiMedia1",    nullptr,   1, true},
    {"MultiMedia1 Mixer TERT_MI2S_TX",         nullptr,   1, true},
    {"DEC1 MUX",                               "DMIC1",   0, false},
    {"DEC1 Volume",                            nullptr,  92, true},
};

constexpr size_t kSettingCount = sizeof(kSettings) / sizeof(kSettings[0]);

void log_msg(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[audio-init] %s\n", buf);
    // also emit to kmsg so it survives into dmesg
    int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kmsg >= 0) {
        dprintf(kmsg, "[audio-init] %s\n", buf);
        close(kmsg);
    }
}

bool wait_for_path(const char* path, int tries, int delay_ms) {
    for (int i = 0; i < tries; ++i) {
        if (access(path, F_OK) == 0) {
            return true;
        }
        struct timespec ts {0, delay_ms * 1000000L};
        nanosleep(&ts, &ts);
    }
    return false;
}

int open_ctl() {
    const char* path = "/dev/snd/controlC0";
    if (!wait_for_path(path, 100, 100)) {
        log_msg("controlC0 not ready");
        return -1;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        log_msg("open %s failed: %s", path, strerror(errno));
    }
    return fd;
}

unsigned int count_controls(int fd) {
    struct snd_ctl_elem_list list {};
    list.space = 0;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        return 0;
    }
    return list.count;
}

bool find_control_by_name(int fd, const char* name, struct snd_ctl_elem_id* out_id) {
    unsigned int total = count_controls(fd);
    if (total == 0) {
        return false;
    }

    struct snd_ctl_elem_id* ids = static_cast<snd_ctl_elem_id*>(
        calloc(total, sizeof(struct snd_ctl_elem_id)));
    if (!ids) {
        return false;
    }

    struct snd_ctl_elem_list list {};
    list.space = total;
    list.pids = ids;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        free(ids);
        return false;
    }

    bool found = false;
    for (unsigned int i = 0; i < list.used; ++i) {
        if (strncmp(reinterpret_cast<const char*>(ids[i].name),
                    name, sizeof(ids[i].name)) == 0) {
            *out_id = ids[i];
            found = true;
            break;
        }
    }
    free(ids);
    return found;
}

bool get_info(int fd, struct snd_ctl_elem_id* id, struct snd_ctl_elem_info* info) {
    memset(info, 0, sizeof(*info));
    info->id = *id;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info) < 0) {
        return false;
    }
    return true;
}

int find_enum_item(int fd, struct snd_ctl_elem_id* id, const char* desired) {
    struct snd_ctl_elem_info info {};
    info.id = *id;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
        return -1;
    }
    if (info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        return -1;
    }
    unsigned int items = info.value.enumerated.items;
    for (unsigned int i = 0; i < items; ++i) {
        memset(&info, 0, sizeof(info));
        info.id = *id;
        info.value.enumerated.item = i;
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
            continue;
        }
        if (strncmp(info.value.enumerated.name, desired,
                    sizeof(info.value.enumerated.name)) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool set_enum(int fd, struct snd_ctl_elem_id* id, const char* value) {
    int idx = find_enum_item(fd, id, value);
    if (idx < 0) {
        log_msg("enum item '%s' not found on '%s'", value, id->name);
        return false;
    }
    struct snd_ctl_elem_value val {};
    val.id = *id;
    val.value.enumerated.item[0] = static_cast<unsigned int>(idx);
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        log_msg("write enum '%s' = '%s' failed: %s", id->name, value, strerror(errno));
        return false;
    }
    log_msg("set enum '%s' = '%s' (item %d)", id->name, value, idx);
    return true;
}

bool set_integer(int fd, struct snd_ctl_elem_id* id, long value) {
    struct snd_ctl_elem_value val {};
    val.id = *id;
    val.value.integer.value[0] = value;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        log_msg("write '%s' = %ld failed: %s", id->name, value, strerror(errno));
        return false;
    }
    log_msg("set '%s' = %ld", id->name, value);
    return true;
}

}  // namespace

int main() {
    int fd = open_ctl();
    if (fd < 0) {
        mkdir("/run/onux", 0755);
        int f = open("/run/onux/audio.failed", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (f >= 0) close(f);
        return 1;
    }

    log_msg("card0 ready, applying %zu mixer settings", kSettingCount);
    int ok = 0;
    int skipped = 0;
    for (size_t i = 0; i < kSettingCount; ++i) {
        const ControlSetting& s = kSettings[i];
        struct snd_ctl_elem_id id {};
        if (!find_control_by_name(fd, s.name, &id)) {
            log_msg("control '%s' not found, skipping", s.name);
            ++skipped;
            continue;
        }
        bool done = false;
        if (s.is_integer) {
            done = set_integer(fd, &id, s.int_value);
        } else {
            done = set_enum(fd, &id, s.str_value);
        }
        if (done) {
            ++ok;
        }
    }

    close(fd);
    mkdir("/run/onux", 0755);
    const char* state = (ok > 0) ? "/run/onux/audio.ready" : "/run/onux/audio.failed";
    int sf = open(state, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (sf >= 0) {
        dprintf(sf, "%d/%zu settings applied, %d skipped\n", ok, kSettingCount, skipped);
        close(sf);
    }
    log_msg("done: %d/%zu applied, %d skipped", ok, kSettingCount, skipped);
    return 0;
}
